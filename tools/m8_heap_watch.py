#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""M8: спостереження за heap по UART0 протягом N секунд (BT + телефон). Працює і на релізі (рядки «probe free=…» зі збірок *_release_probe),
і на діагностичній збірці (скрипт сам шле DBG,heap раз на --every с; рядки «[dbg]/[periodic] free=…»).

  python tools/m8_heap_watch.py --port COM5 --secs 180                (реліз *_probe: лише слухає)
  python tools/m8_heap_watch.py --port COM5 --secs 180 --dbg --every 5   (esp32dev_usb / esp32dev: питає DBG,heap)
  python tools/m8_heap_watch.py --selftest

Перед запуском: плата в стані BT + телефон (музика грає), монітор закрито. Скрипт друкує кожен зразок (час, free, largest, min_free),
а наприкінці — мін./медіану/макс. free, мін. largest і скільки зразків нижче порогів (--need-free, типово 16500).
Код виходу: 0 — мін. free ≥ порога; 1 — нижче; 2 — зразків немає.
"""
import argparse
import re
import statistics
import sys
import time

RE = re.compile(r"\bfree=(\d+) largest=(\d+) min_free=(\d+)")


def parse(line):
    """(free, largest, min_free) з рядка heap-логу або None. Рядки caps[...] (total=…) і інші пропускаються."""
    if "free=" not in line or "caps[" in line:
        return None
    m = RE.search(line)
    return (int(m.group(1)), int(m.group(2)), int(m.group(3))) if m else None


def selftest():
    ok = parse("[10003][E][heap] probe free=17108 largest=16372 min_free=10480") == (17108, 16372, 10480)
    ok &= parse("[113688][I][heap] [dbg] free=16340 largest=15860 min_free=9588") == (16340, 15860, 9588)
    ok &= parse("[137884][I][heap] caps[dbg] src=bt bt=1 usb=1 | 8BIT total=16340 largest=15860 min=9588") is None
    ok &= parse("TX TIME,25,267") is None
    print("selftest:", "OK" if ok else "FAIL")
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port")
    ap.add_argument("--baud", type=int, default=460800)
    ap.add_argument("--secs", type=int, default=180)
    ap.add_argument("--dbg", action="store_true", help="слати DBG,heap (діагностична збірка)")
    ap.add_argument("--every", type=float, default=5.0)
    ap.add_argument("--need-free", type=int, default=16500)
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if not a.port:
        ap.error("потрібен --port")
    import serial  # pip install pyserial

    s = serial.Serial()
    s.port, s.baudrate, s.timeout = a.port, a.baud, 0.05
    s.dtr = False
    s.rts = False
    s.open()
    t0 = time.time()
    nextq = t0 + 1.0
    buf = b""
    rows = []
    while time.time() - t0 < a.secs:
        if a.dbg and time.time() >= nextq:
            s.write(b"DBG,heap\n")
            nextq += a.every
        d = s.read(4096)
        if not d:
            continue
        buf += d
        while b"\n" in buf:
            ln, buf = buf.split(b"\n", 1)
            t = ln.decode("utf-8", "replace").replace("\r", "").strip()
            r = parse(t)
            if r:
                rows.append((time.time() - t0, r))
                print("%6.1f c  free=%d largest=%d min_free=%d" % (rows[-1][0], r[0], r[1], r[2]), flush=True)
    s.close()
    if not rows:
        print("Зразків немає: плата мовчить або збірка без heap-логу (потрібен *_release_probe чи діагностична збірка з --dbg).")
        return 2
    fr = [r[1][0] for r in rows]
    lg = [r[1][1] for r in rows]
    low = [x for x in fr if x < a.need_free]
    print("\nПІДСУМОК: зразків %d | free мін/медіана/макс %d/%d/%d | largest мін %d | min_free пристрою %d" % (
        len(rows), min(fr), int(statistics.median(fr)), max(fr), min(lg), min(r[1][2] for r in rows)))
    print("Нижче порогу %d: %d з %d зразків" % (a.need_free, len(low), len(rows)))
    return 0 if not low else 1


if __name__ == "__main__":
    sys.exit(main())
