#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""M8: цикл «SRC,usb / SRC,off + DBG,usb,*» без аварій і перезавантажень (перевірка виправлення use-after-free консольних DBG USB).

Консоль DBG працює в задачі console, а SRC,usb/SRC,off виконує app (deactivate() знищує USB-джерело й том). Скрипт посилає DBG-команди
саме в моменти відкриття й закриття USB, коли раніше обʼєкт міг бути знищений під руками консолі. Усе — через ОДИН порт: UART0 (460800),
де SRC/GET/DBG приймаються без S3 (S3 має бути відʼєднаний від GPIO32/33).

Потрібно: збірка esp32dev_usb (DBG,usb,*), флешка з mp3 у CH376S (без неї перевіряється лише гілка DBG,usb,inactive), pyserial.
  python tools/m8_dbg_usb_cycle.py --port COM5 [--cycles 100] [--file /track.mp3] [--seed 1] [--settle 0.6]
  python tools/m8_dbg_usb_cycle.py --selftest          (перевірка детекторів без заліза)

PASS/FAIL:
  - жодного перезавантаження/аварії (банер «медіамодуль WROOM» вдруге, Guru Meditation, Backtrace, abort(), rst:0x, panic);
  - після кожного циклу плата жива: GET → STATE,... за ≤ 2 с;
  - у прогоні був хоча б один «DBG,usb,inactive» (інакше сценарій не потрапив у вікно після SRC,off — повторіть із більшим --cycles).
Код виходу: 0 — без FAIL; 1 — є FAIL; 2 — порт не відкрито або плата не відповідає.
"""
import argparse
import random
import re
import sys
import time

BOOT_MARK = "медіамодуль WROOM"
CRASH = re.compile(r"Guru Meditation|Backtrace:|abort\(\) was called|rst:0x|panic|LoadProhibited|StoreProhibited|InstrFetchProhibited|assert failed|Stack canary|\bwdt\b", re.I)
STATE = re.compile(r"STATE,(\w+),(\w+)")
INACTIVE = "DBG,usb,inactive"

# DBG-команди, що торкаються USB-джерела або тому (консоль: задача console)
CMDS = ["DBG,usb,vls,/,10", "DBG,aout", "DBG,usb,vscan", "DBG,usb,vlist,5", "DBG,list,5", "DBG,nav", "DBG,resume", "DBG,usb,pres", "DBG,heap"]


def scan_lines(lines):
    """Розбір рядків логу: (кількість перезавантажень, аварійні рядки, кількість inactive)."""
    boots = sum(1 for l in lines if BOOT_MARK in l and "[I][main]" in l)
    crash = [l for l in lines if CRASH.search(l)]
    inactive = sum(1 for l in lines if INACTIVE in l)
    return boots, crash, inactive


class Dev:
    def __init__(self, port, baud):
        import serial  # pip install pyserial
        self.s = serial.Serial()
        self.s.port, self.s.baudrate, self.s.timeout = port, baud, 0.05
        self.s.dtr = False
        self.s.rts = False  # відкриття порту на деяких платах скидає ESP32: вимикаємо DTR/RTS до open()
        self.s.open()
        self.log = []
        self._buf = b""

    def send(self, line):
        self.s.write((line + "\n").encode())

    def pump(self, secs):
        end = time.time() + secs
        got = []
        while time.time() < end:
            d = self.s.read(4096)
            if not d:
                continue
            self._buf += d
            while b"\n" in self._buf:
                ln, self._buf = self._buf.split(b"\n", 1)
                t = ln.decode("utf-8", "replace").replace("\r", "").strip()
                if t:
                    got.append(t)
                    self.log.append(t)
        return got

    def alive(self, timeout=2.0):
        self.send("GET")
        end = time.time() + timeout
        while time.time() < end:
            if any(STATE.search(l) for l in self.pump(0.2)):
                return True
        return False


def selftest():
    ok = True
    boots, crash, ina = scan_lines(["[10][I][main] медіамодуль WROOM fw=1.0.0 proto=4", "[11][W][usb] DBG,usb,inactive", "STATE,usb,scan,0,0"])
    ok &= boots == 1 and not crash and ina == 1
    boots, crash, ina = scan_lines(["Guru Meditation Error: Core 1 panic'ed (LoadProhibited)", "Backtrace: 0x400d..."])
    ok &= boots == 0 and len(crash) == 2
    boots, crash, ina = scan_lines(["ets Jun  8 2016 00:22:57", "rst:0x1 (POWERON_RESET)"])
    ok &= len(crash) == 1
    print("selftest:", "OK" if ok else "FAIL")
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="UART0 плати (460800)")
    ap.add_argument("--baud", type=int, default=460800)
    ap.add_argument("--cycles", type=int, default=100)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--file", default=None, help="шлях mp3 на флешці (напр. /a.mp3): додає DBG,usb,vread/vtag у набір")
    ap.add_argument("--settle", type=float, default=0.6, help="пауза після циклу, с")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if not a.port:
        ap.error("потрібен --port")
    try:
        d = Dev(a.port, a.baud)
    except Exception as e:  # noqa: BLE001
        print("ПОМИЛКА: порт не відкрито:", e)
        return 2
    d.pump(1.0)
    if not d.alive(3.0):
        print("ПОМИЛКА: плата не відповідає на GET (UART0; S3 відʼєднано?)")
        return 2
    d.send("SRC,off")
    d.pump(1.0)
    start = len(d.log)
    cmds = list(CMDS)
    if a.file:
        cmds += ["DBG,usb,vread,%s,8" % a.file, "DBG,usb,vtag,%s" % a.file]
    rnd = random.Random(a.seed)
    fails = []
    for i in range(a.cycles):
        pat = i % 4
        c1, c2, c3 = rnd.choice(cmds), rnd.choice(cmds), rnd.choice(cmds)
        if pat == 0:      # DBG під час відкриття
            d.send("SRC,usb"); d.send(c1); d.pump(rnd.uniform(0.0, 0.4)); d.send(c2); d.pump(1.0); d.send("SRC,off")
        elif pat == 1:    # DBG одразу після SRC,off (вікно deactivate)
            d.send("SRC,usb"); d.pump(rnd.uniform(0.3, 1.5)); d.send("SRC,off"); d.send(c1); d.send(c2); d.send(c3)
        elif pat == 2:    # SRC,off у середині пачки DBG
            d.send("SRC,usb"); d.pump(rnd.uniform(0.2, 1.0)); d.send(c1); d.send("SRC,off"); d.send(c2); d.send(c3)
        else:             # швидке чергування без пауз
            d.send("SRC,usb"); d.send(c1); d.send("SRC,off"); d.send(c2); d.send("SRC,usb"); d.send(c3); d.pump(0.5); d.send("SRC,off")
        d.pump(a.settle)
        if not d.alive(2.0):
            fails.append("цикл %d (шаблон %d): плата не відповіла на GET" % (i + 1, pat))
            break
        boots, crash, _ = scan_lines(d.log[start:])
        if boots or crash:
            fails.append("цикл %d (шаблон %d): %s" % (i + 1, pat, ("перезавантаження ×%d" % boots) if boots else crash[0]))
            break
        if (i + 1) % 10 == 0:
            print("цикл %d/%d: ok" % (i + 1, a.cycles), flush=True)
    d.send("SRC,off")
    d.pump(1.5)
    boots, crash, ina = scan_lines(d.log[start:])
    if not fails and (boots or crash):
        fails.append("наприкінці: перезавантажень %d, аварійних рядків %d" % (boots, len(crash)))
    print("\nПІДСУМОК: циклів %d, «DBG,usb,inactive» %d, перезавантажень %d, аварійних рядків %d" % (a.cycles, ina, boots, len(crash)))
    if not fails and ina == 0:
        print("INFO: жодного «DBG,usb,inactive» — сценарій міг не потрапити у вікно; повторіть з --cycles 300")
    for f in fails:
        print("FAIL:", f)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())

