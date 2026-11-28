#!/usr/bin/env python3
"""M4c3: замок NVS при USB-play. Консоль UART0 (460800). Закрийте pio monitor перед запуском.
Порівнює приріст underrun/read_fail за N перемикань SHUF/REP/LVL (кожне — запис NVS) з контрольним інтервалом без команд.
Запуск: python tools\\m4c3_nvs_check.py --dbg COM5 --count 100 [--gap 0.5] [--seq "LVL,usb,-10;LVL,usb,-12"]
M8: --seq — власний перелік команд через «;» (типово SHUF/REP/LVL, що пишуть у NVS); LVL не пише в NVS — так відділяється вплив запису у флеш.
Скрипт також скидає й друкує DBG,nvs (скільки записів NVS пройшло під замком USB, скільки без нього)."""
import argparse, re, sys, time
import serial

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dbg", required=True)
    ap.add_argument("--baud", type=int, default=460800)
    ap.add_argument("--count", type=int, default=100)
    ap.add_argument("--gap", type=float, default=0.5, help="пауза між командами, с")
    ap.add_argument("--seq", default=None, help="команди через «;» замість типового набору (M8)")
    a = ap.parse_args()
    s = serial.Serial(a.dbg, a.baud, timeout=0.05)
    buf = []

    def pump(t):
        end = time.time() + t
        while time.time() < end:
            d = s.read(4096)
            if d:
                for ln in d.decode("utf-8", "replace").replace("\r", "").split("\n"):
                    if ln.strip():
                        buf.append(ln)

    def send(c):
        s.write((c + "\n").encode())
        s.flush()

    def mark():
        return len(buf)

    def since(m):
        return buf[m:]

    def decode():
        m = mark()
        send("DBG,decode")
        pump(1.5)
        txt = "\n".join(since(m))
        u = re.search(r"underrun=(\d+)", txt)
        return int(u.group(1)) if u else None

    def bad(lines):
        return [l for l in lines if re.search(r"read_fail|ERR,read|перезапуск читання|скан розпочато|ВІДМОВА", l)]

    send("SRC,off")  # M8: попередній прогін міг лишити USB активним — повторне SRC,usb ідемпотентне й не дало б STATE,usb,play
    pump(1.5)
    send("SRC,usb")
    t0 = time.time()
    while time.time() - t0 < 12:
        pump(0.3)
        if any("STATE,usb,play" in l for l in buf):
            break
    else:
        print("ПОМИЛКА: STATE,usb,play не дочекались (флешка вставлена?)")
        return 2
    pump(3.0)
    dur = a.count * a.gap
    # контроль: той самий інтервал без команд
    u0 = decode(); m = mark(); pump(dur); u1 = decode()
    ctl_bad = bad(since(m))
    # з командами: чергуємо SHUF/REP/LVL
    seq = [x.strip() for x in a.seq.split(";") if x.strip()] if a.seq else ["SHUF,0", "SHUF,1", "REP,0", "REP,2", "LVL,usb,-10", "LVL,usb,-12"]
    send("DBG,nvs,reset"); pump(0.5)
    m = mark(); v0 = decode()
    for i in range(a.count):
        send(seq[i % len(seq)])
        pump(a.gap)
    v1 = decode()
    mn = mark(); send("DBG,nvs"); pump(1.0)
    nvs_lines = [l for l in since(mn) if "nvs:" in l]
    cmd_bad = bad(since(m))
    skips = [l for l in since(m) if re.search(r"перехід '[ne]'|кінець треку", l)]
    print(f"\nКонтроль (без команд, {dur:.0f} с):  underrun {u0} -> {u1}  (+{u1-u0 if None not in (u0,u1) else '?'})  збоїв читання: {len(ctl_bad)}")
    print(f"З командами ({a.count} шт, {dur:.0f} с):    underrun {v0} -> {v1}  (+{v1-v0 if None not in (v0,v1) else '?'})  збоїв читання: {len(cmd_bad)}")
    print(f"Пропусків/змін треку під час команд: {len(skips)}")
    print("NvsGate:", nvs_lines[-1].strip() if nvs_lines else "немає відповіді DBG,nvs (стара збірка?)")
    for l in (ctl_bad + cmd_bad)[:10]:
        print("  !", l)
    ok = not cmd_bad and None not in (u0, u1, v0, v1) and (v1 - v0) <= (u1 - u0) + 3
    print("ПІДСУМОК:", "УСПІХ" if ok else "ПЕРЕВІРТЕ (див. числа вище)")
    send("SRC,off")  # M8: повернути пристрій у src=off, щоб наступний прогін стартував з чистого стану
    pump(1.0)
    return 0 if ok else 1

if __name__ == "__main__":
    sys.exit(main())
