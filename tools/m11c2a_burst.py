#!/usr/bin/env python3
"""M11c2a: 200 запитів LIST,1201,32 по UART1 під час відтворення. Порт COM7 має бути вільний (закрити монітор).
Запуск: python tools\\m11c2a_burst.py COM7 [кількість]   Потрібен pyserial (є в середовищі PlatformIO: pio pkg exec -- python ...)."""
import sys, time
import serial

def xor(b):
    x = 0
    for c in b.encode("utf-8"):
        x ^= c
    return x

def frame(b): return "$%s*%02X\n" % (b, xor(b))

def valid(line):
    line = line.strip()
    if not (line.startswith("$") and "*" in line): return None
    body, _, hx = line[1:].rpartition("*")
    return body if hx.upper() == "%02X" % xor(body) else None

port = sys.argv[1] if len(sys.argv) > 1 else "COM7"
n = int(sys.argv[2]) if len(sys.argv) > 2 else 200
s = serial.Serial(port, 921600, timeout=0.5)
s.reset_input_buffer()
ok = bad = err = timeout = 0
t_max = 0.0
for i in range(n):
    s.write(frame("LIST,1201,32").encode())
    t0 = time.time(); got = False
    while time.time() - t0 < 0.5:
        line = s.readline().decode("utf-8", "replace")
        body = valid(line)
        if body is None:
            if line.strip().startswith("$"): bad += 1
            continue
        if body.startswith("LIST,"): ok += 1; got = True; t_max = max(t_max, time.time() - t0); break
        if body.startswith("ERR,"): err += 1; got = True; break
    if not got: timeout += 1
    time.sleep(0.05)
print("запитів %d: LIST ok=%d ERR=%d без відповіді=%d погана сума=%d, макс. відповідь %.0f мс" % (n, ok, err, timeout, bad, t_max * 1000))
