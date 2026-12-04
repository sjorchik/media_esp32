#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""M9b (п. C4): стрес перемикання BT → sd/usb з реконектом телефона. Шукає зависання app після `SRC,bt` → `SRC,<src>`.

Контекст: planner_hang_300b — app стояла ≈257 с після bt->sd, коли телефон підключився під час перемикання; STATE,sd,play не надсилався.
Скрипт відтворює саме цю послідовність: SRC,bt → чекає BT,connected → НЕГАЙНО SRC,sd (або usb) → перевіряє, що за ≤ --state-timeout с
приходить STATE,<src>,play|idle і що HB не зупинявся довше за --hb-gap с.

Потрібно: ДІАГНОСТИЧНА збірка (esp32dev_usb; реліз без DBG для частини з --dbg не працює), pyserial; телефон, що сам перепідключається до модуля
(спарений, Bluetooth увімкнено, у зоні дії). На модулі повинні бути потрібні носії (SD з mp3; для --to usb — флешка).
  --ctl COMx : USB-UART адаптер на UART1 модуля (921600; адаптер TX -> GPIO32, RX <- GPIO33, GND), S3 відʼєднано;
  --dbg COMy : (необовʼязково) штатний USB плати (UART0, 460800), монітор закрито — тоді при зависанні друкуються рядки сторожі `app у <де> N мс`.
  python tools/m9b_bt_switch.py --ctl COMx [--dbg COMy] [--iters 100] [--to sd|usb|both] [--log m9b.log] [--uart0-log uart0.log]
  --uart0-log : повний запис UART0 з часовими мітками (потрібен --dbg); якщо модуль перезавантажиться (READY), тут буде повідомлення про паніку/Backtrace
  python tools/m9b_bt_switch.py --selftest      (перевірка аналізу на синтетичних кадрах, без портів)

Ітерація: SRC,bt → (чекає STATE,bt,* і BT,connected,<імʼя>, до --connect-timeout с; не дочекались — ітерація «без телефона», в підсумок
зависань не йде) → SRC,<to> без паузи → до --state-timeout с чекає STATE,<to>,play|idle. Зависла ітерація (немає STATE) чекає ще до
--recover-wait с (скільки триває зависання), далі SRC,off і наступна ітерація. Пауза між ітераціями --gap с.
Підсумок: ітерацій, з телефоном, зависань (номери, скільки тривало, рядки сторожі), макс. розрив HB, READY посеред прогону (перезавантаження).
Код виходу: 0 — завислих ітерацій і розривів HB > --hb-gap немає, перезавантажень немає; 1 — є; 2 — не вдалось почати (порт, немає HB).
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from m5c4_frames import Rx, make_frame  # noqa: E402

try:
    import m5c5_src_stress as S  # noqa: E402  (open_port, Dbg — перевикористання)
except Exception:  # noqa: BLE001  (selftest без pyserial)
    S = None

RE_APP_WHERE = re.compile(r"app у \S+ \d+ мс|app: активних міток нема|найдовша завершена мітка")


# ---------------------------------------------------------------- чисті функції аналізу (перевіряються --selftest)
def state_latency(frames, t0, target, timeout):
    """frames: [(t, name, args)] у порядку приходу. Повертає (с від t0 до першого STATE,<target>,play|idle, або None, якщо не прийшов за timeout)."""
    for t, name, args in frames:
        if t < t0:
            continue
        if name == "STATE" and len(args) > 1 and args[0] == target and args[1] in ("play", "idle"):
            d = t - t0
            return d if d <= timeout else None
    return None


def max_hb_gap(frames, t_from, t_to):
    """Найбільший розрив між сусідніми HB у [t_from, t_to]; краї вікна враховуються (відсутність HB на початку/кінці теж розрив).
    Немає жодного HB у вікні → довжина вікна."""
    hb = [t for t, name, _ in frames if name == "HB" and t_from <= t <= t_to]
    if not hb:
        return max(0.0, t_to - t_from)
    pts = [t_from] + hb + [t_to]
    return max(b - a for a, b in zip(pts, pts[1:]))


def first_frame(frames, t0, name, pred=None):
    """Час першого кадру name (з pred(args)) не раніше t0, або None."""
    for t, n, args in frames:
        if t >= t0 and n == name and (pred is None or pred(args)):
            return t
    return None


def classify(frames, t_switch, target, state_timeout, hb_gap, t_end):
    """Результат ітерації після SRC,<target> у t_switch: dict(ok, latency, hb_gap, hung, hb_stop)."""
    lat = state_latency(frames, t_switch, target, state_timeout)
    gap = max_hb_gap(frames, t_switch, t_end)
    hung = lat is None
    hb_stop = gap > hb_gap
    return {"ok": not hung and not hb_stop, "latency": lat, "hb_gap": gap, "hung": hung, "hb_stop": hb_stop}


# ---------------------------------------------------------------- прогін
class Run:
    def __init__(self, ser, rx, dbg, args, logf):
        self.ser, self.rx, self.dbg, self.a, self.logf = ser, rx, dbg, args, logf

    def log(self, s):
        print(s, flush=True)
        if self.logf:
            self.logf.write(s + "\n")
            self.logf.flush()

    def send(self, body):
        self.ser.write(make_frame(body))
        self.ser.flush()

    def frames_since(self, mark):
        return [(f.t, f.name, f.args) for f in self.rx.since(mark)]

    def wait_for(self, mark, name, pred, timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            t = first_frame(self.frames_since(mark), 0.0, name, pred)
            if t is not None:
                return t
            time.sleep(0.05)
        return None

    def dbg_where(self, dmark):
        if not self.dbg:
            return []
        with self.dbg.lock:
            return [s for _, s in self.dbg.lines[dmark:] if RE_APP_WHERE.search(s)]

    def to_off(self):
        """Повернути модуль у off і дочекатись STATE,off: ітерація завжди починається з BT з off (без «вже активне» без кадру STATE)."""
        mark = self.rx.count()
        self.send("SRC,off")
        self.wait_for(mark, "STATE", lambda x: x[:1] == ["off"], 3.0)

    def iteration(self, n, target):
        a = self.a
        mark = self.rx.count()
        dmark = len(self.dbg.lines) if self.dbg else 0
        t_start = time.monotonic()
        self.send("SRC,bt")
        if self.wait_for(mark, "STATE", lambda x: len(x) > 1 and x[0] == "bt", 5.0) is None:
            self.to_off()
            return {"n": n, "target": target, "phone": False, "note": "немає STATE,bt за 5 с"}
        if self.wait_for(mark, "BT", lambda x: x[:1] == ["connected"], a.connect_timeout) is None:
            self.to_off()
            return {"n": n, "target": target, "phone": False, "note": "телефон не підключився за %.0f с" % a.connect_timeout}
        t_switch = time.monotonic()  # НЕГАЙНО після BT,connected — це і є гонка
        mark2 = self.rx.count()
        self.send("SRC," + target)
        end = t_switch + a.state_timeout
        while time.monotonic() < end:
            if state_latency(self.frames_since(mark2), t_switch, target, a.state_timeout) is not None:
                break
            time.sleep(0.05)
        t_end = time.monotonic()
        res = classify(self.frames_since(mark), t_switch, target, a.state_timeout, a.hb_gap, t_end)
        res.update({"n": n, "target": target, "phone": True, "note": "", "dur_hung": None, "where": []})
        if res["hung"]:  # скільки триває зависання (до --recover-wait)
            rec = self.wait_for(mark2, "STATE", lambda x: len(x) > 1 and x[0] == target and x[1] in ("play", "idle"), a.recover_wait)
            res["dur_hung"] = (rec - t_switch) if rec is not None else None
            res["note"] = "STATE,%s,play|idle не прийшов за %.1f с; відновлення: %s" % (
                target, a.state_timeout, ("через %.1f с" % res["dur_hung"]) if rec is not None else "НЕ за %.0f с" % a.recover_wait)
            time.sleep(1.0)  # сторожа sdsrc друкує дамп через ~3 с після скану; даємо йому дійти
            res["where"] = self.dbg_where(dmark)
        self.send("SRC,off")
        self.wait_for(self.rx.count(), "STATE", lambda x: x[:1] == ["off"], 3.0)
        return res

    def run(self):
        a = self.a
        targets = ["sd", "usb"] if a.to == "both" else [a.to]
        results = []
        t0 = time.monotonic()
        self.to_off()  # M9b: автостарт після скидання плати може лишити модуль у BT — стартуємо з off
        time.sleep(1.0)
        mark0 = self.rx.count()
        for n in range(1, a.iters + 1):
            r = self.iteration(n, targets[(n - 1) % len(targets)])
            results.append(r)
            self.log("[%3d] %-3s %s" % (n, r["target"], ("ОК  STATE за %.2f с, макс. розрив HB %.2f с" % (r["latency"], r["hb_gap"]))
                                          if r.get("ok") else ("БЕЗ ТЕЛЕФОНА: " + r["note"] if not r["phone"] else "ЗБІЙ: " + r["note"] +
                                                                (" | розрив HB %.2f с" % r["hb_gap"] if r.get("hb_stop") else ""))))
            for w in r.get("where", []):
                self.log("      сторожа: " + w)
            time.sleep(a.gap)
        return results, self.frames_since(mark0), t0


def summarize(results, frames, t0, hb_gap):
    ph = [r for r in results if r["phone"]]
    hung = [r for r in ph if r.get("hung")]
    hbs = [r for r in ph if r.get("hb_stop")]
    ready = sum(1 for _, name, _ in frames if name == "READY")
    gap_all = max_hb_gap(frames, frames[0][0], frames[-1][0]) if frames else 0.0
    L = ["", "================ M9b: підсумок стресу bt -> sd/usb ================",
         "Ітерацій %d, з телефоном %d, без телефона %d | прогін %.0f с" % (len(results), len(ph), len(results) - len(ph), time.monotonic() - t0),
         "Завислих (STATE не прийшов у межах ліміту): %d%s" % (len(hung), (" — №" + ", ".join(str(r["n"]) for r in hung)) if hung else ""),
         "Розривів HB > %.1f с після SRC: %d | макс. розрив HB за весь прогін %.2f с | READY посеред прогону: %d" % (hb_gap, len(hbs), gap_all, ready)]
    for r in hung:
        L.append("   №%d (%s): %s" % (r["n"], r["target"], r["note"]))
    code = 1 if (hung or hbs or ready) else 0
    L.append("РЕЗУЛЬТАТ: %s" % ("PASS" if code == 0 else "FAIL"))
    return L, code


def selftest():
    bad = 0

    def chk(title, ok):
        nonlocal bad
        bad += not ok
        print("[%s] %s" % ("ok" if ok else "НЕВІРНО", title))

    hb = [(float(i), "HB", [str(i)]) for i in range(0, 20)]
    good = hb + [(10.4, "STATE", ["sd", "play"])]
    good.sort(key=lambda f: f[0])
    chk("STATE,sd,play за 0,4 с → latency 0,4", abs(state_latency(good, 10.0, "sd", 5.0) - 0.4) < 1e-9)
    chk("STATE,sd,idle теж приймається", state_latency([(10.2, "STATE", ["sd", "idle"])], 10.0, "sd", 5.0) is not None)
    chk("STATE,sd,scan не рахується", state_latency([(10.2, "STATE", ["sd", "scan"])], 10.0, "sd", 5.0) is None)
    chk("STATE іншого джерела не рахується", state_latency([(10.2, "STATE", ["usb", "play"])], 10.0, "sd", 5.0) is None)
    chk("STATE пізніше за ліміт → None", state_latency([(16.0, "STATE", ["sd", "play"])], 10.0, "sd", 5.0) is None)
    chk("HB рівний (1 с) → розрив 1,0", abs(max_hb_gap(hb, 5.0, 15.0) - 1.0) < 1e-9)
    chk("HB зник на 4 с → розрив 4", abs(max_hb_gap([f for f in hb if not (8 < f[0] < 12)], 5.0, 15.0) - 4.0) < 1e-9)
    chk("жодного HB у вікні → довжина вікна", max_hb_gap([], 1.0, 4.0) == 3.0)
    r = classify(good, 10.0, "sd", 5.0, 3.0, 15.0)
    chk("нормальна ітерація: ok", r["ok"] and not r["hung"] and not r["hb_stop"])
    r = classify(hb, 10.0, "sd", 5.0, 3.0, 15.0)
    chk("немає STATE → hung, HB живий", r["hung"] and not r["hb_stop"] and not r["ok"])
    r = classify([f for f in good if not (11 < f[0] < 15)], 10.0, "sd", 5.0, 3.0, 20.0)
    chk("HB зупинився → hb_stop", r["hb_stop"] and not r["ok"])
    chk("first_frame з предикатом", first_frame([(1.0, "BT", ["disconnected", "x"]), (2.0, "BT", ["connected", "x"])], 0.0, "BT", lambda a: a[:1] == ["connected"]) == 2.0)
    print("САМОТЕСТ: %s" % ("УСПІХ" if not bad else "ПРОВАЛ (%d)" % bad))
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description="M9b: стрес bt -> sd/usb з реконектом телефона; пошук зависання app")
    ap.add_argument("--ctl", help="COM-порт USB-UART адаптера на UART1 модуля (921600)")
    ap.add_argument("--dbg", help="COM-порт штатного USB плати (UART0, 460800), необовʼязково (рядки сторожі)")
    ap.add_argument("--iters", type=int, default=100, help="кількість ітерацій (за замовч. 100)")
    ap.add_argument("--to", choices=("sd", "usb", "both"), default="sd", help="куди перемикатись після BT,connected (both — по черзі)")
    ap.add_argument("--connect-timeout", type=float, default=20.0, help="скільки чекати BT,connected після SRC,bt, с")
    ap.add_argument("--state-timeout", type=float, default=5.0, help="ліміт на STATE,<src>,play|idle після SRC,<src>, с (за ТЗ 5)")
    ap.add_argument("--hb-gap", type=float, default=3.0, help="допустимий розрив HB, с")
    ap.add_argument("--recover-wait", type=float, default=30.0, help="скільки ще чекати STATE у завислій ітерації (виміряти тривалість), с")
    ap.add_argument("--gap", type=float, default=2.0, help="пауза між ітераціями, с")
    ap.add_argument("--ctl-baud", type=int, default=921600)
    ap.add_argument("--dbg-baud", type=int, default=460800)
    ap.add_argument("--log", help="дублювати вивід у файл")
    ap.add_argument("--uart0-log", help="повний запис UART0 у файл (потрібен --dbg): паніка/Backtrace при перезавантаженні")
    ap.add_argument("--selftest", action="store_true", help="перевірити аналіз на синтетичних кадрах і вийти")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    if not args.ctl:
        ap.error("потрібен --ctl")
    if S is None or S.serial is None:
        print("Потрібен pyserial:  pip install pyserial")
        return 2
    try:
        ser = S.open_port(args.ctl, args.ctl_baud)
        dser = S.open_port(args.dbg, args.dbg_baud) if args.dbg else None
    except Exception as e:  # noqa: BLE001
        print("Не вдалось відкрити порт: %s" % e)
        return 2
    rx = Rx(ser)
    rx.start()
    dbg = None
    raw = None
    if dser:
        raw = open(args.uart0_log, "w", encoding="utf-8") if args.uart0_log else None
        dbg = S.Dbg(dser, raw)
        dbg.start()
    logf = open(args.log, "w", encoding="utf-8") if args.log else None
    run = Run(ser, rx, dbg, args, logf)
    try:
        time.sleep(2.0)
        end = time.monotonic() + 8.0
        while time.monotonic() < end and not any(f.name == "HB" for f in rx.since(0)):
            time.sleep(0.1)
        if not any(f.name == "HB" for f in rx.since(0)):
            print("Немає HB на UART1 за 10 с: перевір проводку (адаптер TX→GPIO32, RX←GPIO33, GND), 921600, S3 відключено")
            return 2
        results, frames, t0 = run.run()
        lines, code = summarize(results, frames, t0, args.hb_gap)
        for s in lines:
            run.log(s)
        return code
    finally:
        rx.stop_flag = True
        if dbg:
            dbg.stop_flag = True
        rx.join(1.0)
        if dbg:
            dbg.join(1.0)
        ser.close()
        if dser:
            dser.close()
        if logf:
            logf.close()
        if raw:
            raw.close()


if __name__ == "__main__":
    sys.exit(main())
