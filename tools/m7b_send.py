#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""M7b: ручне керування модулем по UART1 для hwcheck_M7b.md — шле кадри й друкує відповіді (без HB).

Запуск:  python tools/m7b_send.py COM7 "SCOPE,1" "GET"
Кожне тіло кадру отримує правильну XOR-суму; після кожного — пауза --wait (за замовчуванням 1,5 с) і вивід нових кадрів.
Без тіл кадрів лише слухає --listen секунд (напр. після ребуту): python tools/m7b_send.py COM7 --listen 15
Підключення — як у m5c4_frames.py (адаптер на GPIO32/33, S3 відключений, 921600 8N1).
"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import m5c4_frames as M  # noqa: E402


def main(argv=None):
    ap = argparse.ArgumentParser(description="M7b: надіслати кадри модулю й показати відповіді")
    ap.add_argument("port")
    ap.add_argument("bodies", nargs="*", help="тіла кадрів без $ і суми, напр. SCOPE,1")
    ap.add_argument("--baud", type=int, default=921600)
    ap.add_argument("--wait", type=float, default=1.5, help="пауза після кожного кадру, с")
    ap.add_argument("--listen", type=float, default=0.0, help="лише слухати стільки секунд")
    a = ap.parse_args(argv)
    if M.serial is None:
        print("Потрібен pyserial:  pip install pyserial")
        return 2
    ser = M.serial.Serial(a.port, a.baud, timeout=0.05, write_timeout=2)
    rx = M.Rx(ser)
    rx.start()
    try:
        if a.listen:
            time.sleep(a.listen)
            for f in M.non_hb(rx.since(0)):
                print("<- " + f.text())
        for b in a.bodies:
            mark = rx.count()
            print("-> " + b)
            ser.write(M.make_frame(b))
            ser.flush()
            time.sleep(a.wait)
            for f in M.non_hb(rx.since(mark)):
                print("<- " + f.text())
    finally:
        rx.stop_flag = True
        rx.join(1.0)
        ser.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
