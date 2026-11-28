#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""M8 (розд. 5): hot-plug SD-картки БЕЗ детектора (kSdCardDetect = 0). Інтерактивно: скрипт просить вставити/вийняти картку.

Потрібно: будь-яка збірка (діагностична або реліз), USB-UART адаптер на UART1 модуля (921600), pyserial, S3 відʼєднано, монітор UART0 закрито.
  python tools/m8_sd_hotplug.py --ctl COMx [--repeat 3] [--gate-src usb|bt] [--skip-gate]

Кроки (кожен — PASS/FAIL/INFO/SKIP):
  insert / remove     src=off: MEDIA sd=1 після вставлення ≤ ≈4,5 с; MEDIA sd=0 після виймання ≤ ≈4 с (наступне опитування, інтервал 3 с)
  nomedia             SRC,sd без картки → STATE,sd,idle + ERR,no_media, MEDIA не змінюється; повторне SRC,sd → лише ERR,no_media;
                      вставлення при активному (idle) SD → MEDIA sd=1 і скан
  gate                під іншим джерелом (usb/bt) SD не опитується: MEDIA sd=1 приходить лише після SRC,off (≤ ≈4,5 с)
  play_removal        виймання під час відтворення SD: не зависає, MEDIA sd=0 ≤ ≈5 с, GET відповідає, HB без пропусків; потім вставлення
Код виходу 0 — немає FAIL.
"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import m4c2_hotplug as H  # noqa: E402
from m5c4_frames import Ctx, Rx, non_hb, send  # noqa: E402

PASS, FAIL, SKIP, INFO = H.PASS, H.FAIL, H.SKIP, H.INFO
rec, ask = H.rec, H.ask


def sd_wait(ctx, want, t_ref, timeout, mark):
    """Час від t_ref до MEDIA sd=want (від'ємний, якщо кадр уже був у потоці до t_ref); None — не прийшло."""
    f, t = H.wait_frame(ctx, mark, lambda f: f.name == "MEDIA" and f.args and f.args[0] == want, timeout)
    return None if f is None else t - t_ref


def sd_state(ctx):
    m = H.get_media(ctx)
    return m[0] if m else None


def wait_sd(ctx, want, timeout):
    """Чекає, поки GET покаже MEDIA sd=want (опитування раз на 3 с + проба ≈0,3 с). True — дочекались."""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if sd_state(ctx) == want:
            return True
        time.sleep(0.4)
    return False


def step_insert_remove(ctx, args):
    send(ctx, "SRC,off")
    time.sleep(1.0)
    ask("Вийміть SD-картку з гнізда (Enter одразу після виймання)")
    if not wait_sd(ctx, "0", 6.0):
        rec("insert", FAIL, "за 6 с після виймання MEDIA sd лишилось %s, очікувалось 0 (чи вийнято картку?)" % sd_state(ctx))
        return
    for i in range(args.repeat):
        mark = ctx.rx.count()
        ask("Вставте SD-картку і натисніть Enter У МОМЕНТ вставлення [%d/%d]" % (i + 1, args.repeat))
        t_ref = time.monotonic()
        dt = sd_wait(ctx, "1", t_ref, 10.0, mark)
        if dt is None:
            rec("insert", FAIL, "MEDIA sd=1 не з'явилось за 10 с")
        elif dt < 0:
            rec("insert", PASS, "MEDIA sd=1 прийшло за %.2f с ДО Enter: реакцію не виміряно, повторіть, натискаючи Enter одночасно з вставленням" % -dt)
        else:
            rec("insert", PASS if dt <= 4.5 else FAIL, "MEDIA sd=1 через %.2f с від Enter (3 с інтервал + монтування; ціль ≤ ≈4,5 с)" % dt)
        time.sleep(1.5)
        mark = ctx.rx.count()
        ask("Вийміть SD-картку і натисніть Enter У МОМЕНТ виймання [%d/%d]" % (i + 1, args.repeat))
        t_ref = time.monotonic()
        dt = sd_wait(ctx, "0", t_ref, 10.0, mark)
        if dt is None:
            rec("remove", FAIL, "MEDIA sd=0 не з'явилось за 10 с")
        elif dt < 0:
            rec("remove", PASS, "MEDIA sd=0 прийшло за %.2f с ДО Enter" % -dt)
        else:
            rec("remove", PASS if dt <= 4.0 else FAIL, "MEDIA sd=0 через %.2f с від Enter (наступне опитування; ціль ≤ ≈4 с)" % dt)


def step_nomedia(ctx, args):
    send(ctx, "SRC,off")
    time.sleep(1.0)
    ask("SD-картки в гнізді НЕМАЄ (вийміть, якщо є; Enter одразу після виймання)")
    if not wait_sd(ctx, "0", 6.0):
        rec("nomedia", FAIL, "за 6 с MEDIA sd лишилось %s без картки" % sd_state(ctx))
        return
    mark = ctx.rx.count()
    send(ctx, "SRC,sd")
    time.sleep(1.5)
    fr = non_hb(ctx.rx.since(mark))
    names = [f.text() for f in fr]
    ok = any(f.name == "STATE" and f.args[:2] == ["sd", "idle"] for f in fr) and any(f.name == "ERR" and f.args[:1] == ["no_media"] for f in fr)
    ok = ok and not any(f.name == "MEDIA" for f in fr)
    rec("nomedia/src", PASS if ok else FAIL, "SRC,sd без картки: %s (очікувалось STATE,sd,idle + ERR,no_media, без MEDIA)" % names)
    mark = ctx.rx.count()
    send(ctx, "SRC,sd")
    time.sleep(1.0)
    fr = non_hb(ctx.rx.since(mark))
    names = [f.text() for f in fr]
    ok = names and all(f.name == "ERR" and f.args[:1] == ["no_media"] for f in fr)
    rec("nomedia/repeat", PASS if ok else FAIL, "повторне SRC,sd: %s (очікувалось лише ERR,no_media)" % names)
    mark = ctx.rx.count()
    ask("SD активне (idle). Вставте SD-картку з mp3 і натисніть Enter У МОМЕНТ вставлення")
    t_ref = time.monotonic()
    dt = sd_wait(ctx, "1", t_ref, 10.0, mark)
    scan = H.wait_frame(ctx, mark, lambda f: f.name == "STATE" and f.args[:2] == ["sd", "scan"], 6.0)[0]
    rec("nomedia/insert", PASS if dt is not None and dt <= 4.5 and scan is not None else FAIL,
        "MEDIA sd=1 %s; STATE,sd,scan %s" % ("через %.2f с" % dt if dt is not None else "не з'явилось", "є" if scan else "немає"))
    send(ctx, "SRC,off")
    time.sleep(1.0)


def step_gate(ctx, args):
    if args.skip_gate:
        rec("gate", SKIP, "--skip-gate")
        return
    send(ctx, "SRC,off")
    time.sleep(1.0)
    ask("Вийміть SD-картку (Enter одразу після виймання)")
    if not wait_sd(ctx, "0", 6.0):
        rec("gate", FAIL, "за 6 с MEDIA sd лишилось %s без картки" % sd_state(ctx))
        return
    send(ctx, "SRC,%s" % args.gate_src)
    time.sleep(2.0)
    mark = ctx.rx.count()
    ask("Активне джерело: %s. Вставте SD-картку, зачекайте 9 с (> 3 інтервалів опитування), потім Enter" % args.gate_src)
    time.sleep(9.0)
    seen = [f.text() for f in ctx.rx.since(mark) if f.name == "MEDIA" and f.args and f.args[0] == "1"]
    rec("gate/under_other", PASS if not seen else FAIL, "під %s MEDIA sd=1 не мало з'являтись (SD не опитується): %s" % (args.gate_src, seen or "тиша"))
    mark = ctx.rx.count()
    send(ctx, "SRC,off")
    t_ref = time.monotonic()
    dt = sd_wait(ctx, "1", t_ref, 10.0, mark)
    rec("gate/after_off", PASS if dt is not None and dt <= 4.5 else FAIL,
        "MEDIA sd=1 %s після SRC,off" % ("через %.2f с" % dt if dt is not None else "не з'явилось за 10 с"))
    time.sleep(1.0)


def step_play_removal(ctx, args):
    send(ctx, "SRC,off")
    time.sleep(1.0)
    if not wait_sd(ctx, "1", 1.0):
        ask("Вставте SD-картку з mp3 (Enter одразу після вставлення)")
        if not wait_sd(ctx, "1", 8.0):
            rec("play_removal", FAIL, "за 8 с MEDIA sd=1 не з'явилось")
            return
    mark = ctx.rx.count()
    send(ctx, "SRC,sd")
    f, _ = H.wait_frame(ctx, mark, lambda f: f.name == "STATE" and f.args[:2] == ["sd", "play"], 20.0)
    if f is None:
        rec("play_removal", FAIL, "STATE,sd,play не настав за 20 с")
        send(ctx, "SRC,off")
        return
    time.sleep(3.0)
    mark = ctx.rx.count()
    ask("SD грає. Вийміть SD-картку і натисніть Enter У МОМЕНТ виймання")
    t_ref = time.monotonic()
    dt = sd_wait(ctx, "0", t_ref, 10.0, mark)
    time.sleep(1.0)
    fr = non_hb(ctx.rx.since(mark))
    names = [f.text() for f in fr]
    gap = H.hb_gaps(ctx, mark)
    g0 = ctx.rx.count()
    send(ctx, "GET")
    gf, _ = H.wait_frame(ctx, g0, lambda f: f.name == "MEDIA", 1.5)
    ok = dt is not None and dt <= 5.0 and gf is not None and gap <= 1.3
    rec("play_removal", PASS if ok else FAIL,
        "MEDIA sd=0 %s; GET %s; макс. пауза HB %.2f с (≤ 1,3); кадри: %s" % ("через %.2f с" % dt if dt is not None else "не з'явилось", "відповів" if gf else "МОВЧИТЬ", gap, names))
    mark = ctx.rx.count()
    ask("Вставте SD-картку назад і натисніть Enter У МОМЕНТ вставлення")
    t_ref = time.monotonic()
    dt = sd_wait(ctx, "1", t_ref, 20.0, mark)
    if dt is None:
        rec("play_removal/reinsert", FAIL, "MEDIA sd=1 не з'явилось за 20 с")
    else:
        rec("play_removal/reinsert", PASS if dt <= 4.5 else INFO, "MEDIA sd=1 через %.2f с (≤ 4,5 с норма; до 13 с після втрати картки через помилки читання — відомо)" % dt)
    send(ctx, "SRC,off")
    time.sleep(1.0)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ctl", required=True, help="COM-порт USB-UART адаптера на UART1 модуля (921600)")
    ap.add_argument("--baud", type=int, default=921600)
    ap.add_argument("--repeat", type=int, default=3)
    ap.add_argument("--gate-src", choices=("usb", "bt"), default="usb", help="джерело для перевірки «під іншим джерелом SD не опитується»")
    ap.add_argument("--skip-gate", action="store_true")
    args = ap.parse_args()
    import serial  # noqa: PLC0415

    ser = serial.Serial(args.ctl, args.baud, timeout=0.05)
    rx = Rx(ser)
    rx.start()
    ctx = Ctx(ser, rx, args)
    try:
        time.sleep(1.5)
        step_insert_remove(ctx, args)
        step_nomedia(ctx, args)
        step_gate(ctx, args)
        step_play_removal(ctx, args)
    finally:
        try:
            send(ctx, "SRC,off")
        except Exception:  # noqa: BLE001
            pass
        rx.stop_flag = True
        ser.close()
    bad = [r for r in H.results if r[1] == FAIL]
    print("\n==== Підсумок: %d PASS, %d FAIL, %d SKIP ====" % (sum(r[1] == PASS for r in H.results), len(bad), sum(r[1] == SKIP for r in H.results)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
