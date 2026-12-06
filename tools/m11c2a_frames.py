#!/usr/bin/env python3
"""M11c2a: кадри S3 -> WROOM з РЕАЛЬНОЮ сумою XOR для ручної перевірки по UART1 (921600 8N1, кінець рядка LF).
Використання: python tools/m11c2a_frames.py            — друкує таблицю
              python tools/m11c2a_frames.py --check '$LIST,1,16*34'   — перевірити суму чужого кадру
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
    ("HELLO (proto_ver лишається 4)", "HELLO,4", "READY,1.0.0,4 + повний стан: STATE, MEDIA, BT, SCOPE, AUTOSTART, LISTID, [TRACK, FOLDER, META, TIME]"),
    ("GET", "GET", "те саме без READY"),
    ("src=sd", "SRC,sd", "STATE,sd,scan; після скану LISTID,<id>,… ПЕРЕД TRACK"),
    ("src=usb", "SRC,usb", "STATE,usb,scan; після скану (8–14 с) LISTID,<id>,… ПЕРЕД TRACK"),
    ("src=bt", "SRC,bt", "LISTID,0,0,0,0 (якщо був чинний список), STATE,bt,…"),
    ("src=off", "SRC,off", "LISTID,0,0,0,0 (якщо був чинний список), STATE,off,idle"),
    ("LIST,1,16", "LIST,1,16", "один кадр LIST,<id>,1,<n≥1>,імена… (n ≤ 16)"),
    ("LIST,1201,32 (USB, ≈1235 треків)", "LIST,1201,32", "LIST,<id>,1201,<n≥1>,… (n ≤ 32; хвіст)"),
    ("FLIST,1,8", "FLIST,1,8", "FLIST,<id>,1,<n≥1>,<трек>,<кількість>,<імʼя>,…"),
    ("LIST за межею", "LIST,5000,1", "ERR,bad_arg,LIST (якщо треків < 5000)"),
    ("FLIST за межею", "FLIST,999,1", "ERR,bad_arg,FLIST"),
    ("LIST,0,5 (синтаксис)", "LIST,0,5", "ERR,bad_arg,LIST — навіть у scan/bt"),
    ("LIST,1,33 (синтаксис)", "LIST,1,33", "ERR,bad_arg,LIST"),
    ("LIST,1 (арність)", "LIST,1", "ERR,bad_arg,LIST"),
    ("LIST під час скану / src=bt / src=off", "LIST,1,5", "ERR,bad_state,LIST"),
    ("FLIST під час скану / src=bt / src=off", "FLIST,1,1", "ERR,bad_state,FLIST"),
    ("PLAYFILE (не цей етап)", "PLAYFILE,3", "ERR,not_implemented,PLAYFILE"),
    ("PLAYFILE з id (не цей етап)", "PLAYFILE,3,1", "ERR,not_implemented,PLAYFILE"),
    ("PLAY", "PLAY", "—"),
    ("STOP", "STOP", "—"),
]

if __name__ == "__main__":
    if len(sys.argv) >= 3 and sys.argv[1] == "--check":
        ok = check(sys.argv[2])
        print("OK" if ok else "BAD")
        sys.exit(0 if ok else 1)
    w = max(len(r[0]) for r in ROWS)
    for name, body, exp in ROWS:
        print("%-*s  %-24s  -> %s" % (w, name, frame(body), exp))
