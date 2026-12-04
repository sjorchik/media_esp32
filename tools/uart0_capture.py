#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# Запис UART0 (460800) у файл з часовими мітками та підсвічуванням аварій.
# Запуск: python tools\uart0_capture.py COM5 --out logs\panic_watch.log [--minutes 60]
# Не запускай одночасно зі скриптом, який сам відкриває цей порт (m5c5 --dbg COM5, m9b_bt_switch --dbg COM5):
# один COM-порт не можна відкрити двома процесами. Для m9b/m5c5 лог UART0 бери з їхнього --uart0-log.
# Код виходу: 0 — рядків PANIC не було; 1 — був хоч один рядок-маркер PANIC; 2 — порт не відкрився або обірвався.
# Лічильники рахують РЯДКИ-маркери, а не події: один збій дає кілька рядків (Guru Meditation + Backtrace + ...).
#
# M10: виправлено відносно прикріпленої версії:
#  1) `import serial` був на рівні модуля: без pyserial навіть `--help` падав traceback-ом → імпорт перенесено в main()
#     з поясненням «pip install pyserial»;
#  2) порт відкривався зі штатними DTR/RTS → на багатьох платах ESP32 це скидає плату при старті запису (у логу зʼявляється
#     «перезавантаження», якого не було; те саме описано в m5c5/m8_heap_watch) → DTR/RTS вимикаються ДО відкриття;
#  3) останній рядок без символа «\n» (обрив посеред рядка під час паніки або Ctrl+C) не записувався → залишок буфера
#     дописується в файл і перевіряється маркерами;
#  4) обрив порту (SerialException/OSError, напр. USB-плата перечепилась) давав traceback без підсумку → тепер у файл
#     пишеться примітка, друкується підсумок, код 2 (коли PANIC не було);
#  5) папка для --out (наприклад, logs\) не створювалась → open() падав вже після відкриття порту → створюється.
import argparse
import os
import re
import sys
import time

МАРКЕРИ = [
    ("PANIC", re.compile(r"Guru Meditation|Backtrace:|abort\(\)|assert failed|panic'ed|Core\s+\d+ panic", re.I)),
    ("ПЕРЕЗАВАНТАЖЕННЯ", re.compile(r"медіамодуль WROOM fw=|rst:0x")),
    ("СТОРОЖА", re.compile(r"Task watchdog|сторожа:", re.I)),
]


def відкрити_порт(serial, назва, швидкість):
    """Відкриває порт, не смикаючи DTR/RTS (інакше плата ESP32 може перезавантажитись)."""
    s = serial.Serial()
    s.port = назва
    s.baudrate = швидкість
    s.timeout = 0.2
    s.dtr = False
    s.rts = False
    s.open()
    return s


def головна(argv=None) -> int:
    ap = argparse.ArgumentParser(
        description="Запис UART0 (консоль медіамодуля) у файл із часовими мітками; підсвічує PANIC, перезавантаження, сторожу. "
                    "Не запускати разом зі скриптом, що сам відкриває той самий порт.")
    ap.add_argument("port", help="COM-порт UART0 (штатний USB плати), напр. COM5")
    ap.add_argument("--baud", type=int, default=460800, help="швидкість (за замовч. 460800)")
    ap.add_argument("--out", required=True, help="файл журналу (папку буде створено)")
    ap.add_argument("--minutes", type=float, default=0, help="0 = до Ctrl+C")
    a = ap.parse_args(argv)
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:  # noqa: BLE001
        pass
    try:
        import serial  # pyserial; імпорт тут, щоб --help працював без нього
    except ImportError:
        print("Потрібен pyserial:  pip install pyserial")
        return 2

    папка = os.path.dirname(os.path.abspath(a.out))
    os.makedirs(папка, exist_ok=True)
    лічильники = {назва: 0 for назва, _ in МАРКЕРИ}
    старт = time.time()
    кінець = старт + a.minutes * 60 if a.minutes > 0 else None
    буфер = b""
    помилка = None

    def обробити(ф, рядок_байти):
        текст = рядок_байти.decode("utf-8", errors="replace").rstrip("\r")
        t = time.time() - старт
        ф.write(f"{t:9.3f} {текст}\n")
        for назва, шаблон in МАРКЕРИ:
            if шаблон.search(текст):
                лічильники[назва] += 1
                print(f"!!! {назва} на {t:.1f} с: {текст[:120]}", flush=True)

    try:
        порт = відкрити_порт(serial, a.port, a.baud)
    except Exception as e:  # noqa: BLE001
        print(f"Не вдалось відкрити порт {a.port}: {e}")
        return 2
    with порт, open(a.out, "w", encoding="utf-8", newline="\n") as ф:
        print(f"Пишу {a.port} @ {a.baud} у {a.out}. Зупинка: Ctrl+C", flush=True)
        try:
            while кінець is None or time.time() < кінець:
                try:
                    буфер += порт.read(4096)
                except (serial.SerialException, OSError) as e:
                    помилка = e
                    break
                while b"\n" in буфер:
                    рядок, буфер = буфер.split(b"\n", 1)
                    обробити(ф, рядок)
                ф.flush()
        except KeyboardInterrupt:
            pass
        if буфер:  # залишок без «\n»: паніка могла обірвати рядок
            обробити(ф, буфер)
        if помилка is not None:
            ф.write(f"{time.time() - старт:9.3f} # ЗАПИС ОБІРВАНО: порт недоступний: {помилка}\n")
            print(f"!!! Порт обірвався: {помилка}", flush=True)
        ф.flush()
    print("Підсумок: " + ", ".join(f"{н}={к}" for н, к in лічильники.items()), flush=True)
    if лічильники["PANIC"]:
        return 1
    return 2 if помилка is not None else 0


if __name__ == "__main__":
    sys.exit(головна())
