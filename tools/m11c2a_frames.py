#!/usr/bin/env python3
"""M11c2a/M11c2b/M12c (proto 6): кадри S3 -> WROOM з РЕАЛЬНОЮ сумою XOR для ручної перевірки по UART1 (921600 8N1, кінець рядка LF).
Використання: python tools/m11c2a_frames.py            — друкує таблицю
              python tools/m11c2a_frames.py --check '$LIST,1,16*34'   — перевірити суму чужого кадру
              python tools/m11c2a_frames.py --frame PLAYFILE,57,12    — кадр із порахованою сумою для довільного BODY (M11c2b)
XOR береться по байтах BODY (між '$' і '*'), 2 великі hex-цифри — як proto::xorSum."""
import sys

def xor(body: str) -> int:
    x = 0
    for b in body.encode("utf-8"):
        x ^= b
    return x

def frame(body: str) -> str:
    return "$%s*%02X" % (body, xor(body))

def check(fr: str) -> bool:
    fr = fr.strip()
    if not (fr.startswith("$") and "*" in fr):
        return False
    body, _, hx = fr[1:].rpartition("*")
    return hx.upper() == "%02X" % xor(body)

ROWS = [
    # (тест, BODY, очікування)
    ("HELLO (proto_ver 6)", "HELLO,6", "READY,1.2.0,6 + повний стан: STATE, MEDIA, BT, SCOPE, AUTOSTART, LISTID, [TRACK, FOLDER, META, TIME]"),
    ("HELLO,5 (чужа версія)", "HELLO,5", "лише READY,1.2.0,6 (без стану й ERR)"),
    ("GET", "GET", "те саме без READY"),
    ("src=sd", "SRC,sd", "STATE,sd,scan; після скану LISTID,<id>,… ПЕРЕД TRACK"),
    ("src=usb", "SRC,usb", "STATE,usb,scan; після скану (чекати LISTID≠0 або STATE,usb,play|idle, доки йде HB; контракт, розд. 6) LISTID,<id>,… ПЕРЕД TRACK"),
    ("src=bt", "SRC,bt", "LISTID,0,0,0,0 (якщо був чинний список), STATE,bt,…"),
    ("src=off", "SRC,off", "LISTID,0,0,0,0 (якщо був чинний список), STATE,off,idle"),
    ("LIST,1,16", "LIST,1,16", "один кадр LIST,<id>,1,<n≥1>,імена… (n ≤ 16)"),
    ("LIST,1201,32 (USB, ≈1235 треків)", "LIST,1201,32", "LIST,<id>,1201,<n≥1>,… (n ≤ 32; хвіст)"),
    ("FLIST,1,8", "FLIST,1,8", "FLIST,<id>,1,<n≥1>,<глибина>,<трек>,<кількість>,<імʼя>,… (v6: 4 поля на запис; pre-order; корінь «/» depth 0 першим; count=0 — проміжна папка; запис ≤ 250 Б, n може бути < 8)"),
    ("LIST за межею", "LIST,5000,1", "ERR,bad_arg,LIST (якщо треків < 5000)"),
    ("FLIST за межею", "FLIST,999,1", "ERR,bad_arg,FLIST"),
    ("LIST,0,5 (синтаксис)", "LIST,0,5", "ERR,bad_arg,LIST — навіть у scan/bt"),
    ("LIST,1,33 (синтаксис)", "LIST,1,33", "ERR,bad_arg,LIST"),
    ("LIST,1 (арність)", "LIST,1", "ERR,bad_arg,LIST"),
    ("LIST під час скану / src=bt / src=off", "LIST,1,5", "ERR,bad_state,LIST"),
    ("FLIST під час скану / src=bt / src=off", "FLIST,1,1", "ERR,bad_state,FLIST"),
    ("PLAYFILE,57", "PLAYFILE,57", "TRACK, FOLDER, META, TIME, STATE (трек 57 грає); вдруге той самий n — перезапуск без TRACK/FOLDER/META"),
    ("PLAYFILE,<n>,<id> (id = чинний LISTID)", "PLAYFILE,57,3", "якщо LISTID = 3 — як без id; інакше ERR,stale_list,PLAYFILE (підставте свій id: --frame)"),
    ("PLAYFILE,57 + чужий id", "PLAYFILE,57,65535", "ERR,stale_list,PLAYFILE, нічого не змінюється"),
    ("PLAYFILE,57,0 (id = 0 — задано)", "PLAYFILE,57,0", "ERR,stale_list,PLAYFILE (чинний id ≥ 1)"),
    ("PLAYFILE,0 (синтаксис)", "PLAYFILE,0", "ERR,bad_arg,PLAYFILE — навіть у scan/bt"),
    ("PLAYFILE за межею", "PLAYFILE,5000", "ERR,bad_arg,PLAYFILE (якщо треків < 5000)"),
    ("PLAYFILE,+1 (синтаксис)", "PLAYFILE,+1", "ERR,bad_arg,PLAYFILE"),
    ("PLAYFILE у scan / src=bt / src=off", "PLAYFILE,3", "ERR,bad_state,PLAYFILE"),
    ("SHUF,1", "SHUF,1", "STATE з shuf=1"),
    ("SHUF,0", "SHUF,0", "STATE з shuf=0"),
    ("SCOPE,1", "SCOPE,1", "SCOPE,1 і TRACK у межах папки"),
    ("SCOPE,0", "SCOPE,0", "SCOPE,0 і TRACK у всьому списку"),
    ("NEXT", "NEXT", "наступний трек (при SCOPE=1 — у тій самій папці)"),
    ("PREV", "PREV", "при позиції > 3 с — перезапуск, інакше попередній (у shuffle — по історії)"),
    ("FNEXT", "FNEXT", "перший трек наступної папки"),
    ("PLAY", "PLAY", "—"),
    ("STOP", "STOP", "—"),
]

if __name__ == "__main__":
    if len(sys.argv) >= 3 and sys.argv[1] == "--check":
        ok = check(sys.argv[2])
        print("OK" if ok else "BAD")
        sys.exit(0 if ok else 1)
    if len(sys.argv) >= 3 and sys.argv[1] == "--frame":  # M11c2b: кадр із реальною сумою для довільного BODY, напр. --frame PLAYFILE,57,12
        print(frame(sys.argv[2]))
        sys.exit(0)
    w = max(len(r[0]) for r in ROWS)
    for name, body, exp in ROWS:
        print("%-*s  %-24s  -> %s" % (w, name, frame(body), exp))
