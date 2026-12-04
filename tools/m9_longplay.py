#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""M9 (п. 3): довге відтворення USB (контроль SD): underrun, розриви TIME і збіг із записами резюме в NVS.

Потрібно: ДІАГНОСТИЧНА збірка (M9b/A: pio run -e esp32dev_usb_longplay — лише вона друкує «[rsm] nvs_write»; на esp32dev_usb
  рядка немає за задумом, на реліз-збірці немає DBG, скрипт не працює), pyserial,
  --ctl COMx : USB-UART адаптер на UART1 модуля (921600; адаптер TX -> GPIO32, RX <- GPIO33, GND), S3 відʼєднано;
  --dbg COMy : штатний USB плати (UART0, 460800), монітор закрито.
  python tools/m9_longplay.py --ctl COMx --dbg COMy [--minutes 30] [--src usb|sd] [--log m9_usb.log]
  python tools/m9_longplay.py --selftest        (перевірка аналізу на синтетичних даних, без портів)

Що робить:
  1. SRC,<src> (usb за замовч.; sd — контроль) і чекає STATE,<src>,play. Для безперервного відтворення шле REP,2 і
     наприкінці повертає попередній REP (STATE при старті). Інших змін стану пристрою немає.
  2. Раз на хвилину: DBG,decode (underrun, write_timeout) і DBG,nvs (записів / під замком USB / missed).
  3. Увесь час по UART1: TIME-кадри (розриви > 1,5 с між сусідніми TIME під час play), HB (розрив > 1,5 с, пропуск seq),
     READY посеред прогону і банер завантаження в UART0 (перезавантаження).
  4. По UART0: рядки прошивки «[rsm] nvs_write key=… ok=… n=… dur_us=…» (лише діагностична збірка, M9) — це час кожного
     запису резюме (rsm_usb / rsm_sd, раз на kResumeSaveMs = 30 с під play після M9b/D; до M9b було 10 с). Час рядка = час ПІСЛЯ запису.
     Рядок є лише в env esp32dev_usb_longplay (RSM_TIMING_LOG=1, M9b/A).
Підсумок: underrun на годину (приріст лічильника за час прогону), кількість і тривалість записів NVS, розриви TIME
(окремо поруч зі зміною треку), і чи збігаються розриви TIME у часі з записами NVS (допуск ±300 мс; --tol).
Порогів немає: скрипт лише вимірює (рішення про відкладені записи — за планувальником). Код виходу: 0 — прогін завершено без
перезавантажень і без розриву HB > 3 с; 1 — було перезавантаження, розрив HB > 3 с або відтворення зупинилось; 2 — не вдалось почати.
Зауваження: лічильник underrun береться з DBG,decode як є; якщо він скидається прошивкою (напр. на новому треку), приріст
рахується з урахуванням скидання (значення після скидання додається цілком) і про скидання скрипт пише в INFO.
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from m5c4_frames import Rx, make_frame  # noqa: E402
import m5c5_src_stress as S  # noqa: E402  (Dbg, open_port, parse_decode — перевикористання)

RE_NVS_W = re.compile(r"\[rsm\] nvs_write key=(\w+) ok=(\d) n=(\d+) dur_us=(\d+)")
RE_NVS_STAT = re.compile(r"nvs: записів=(\d+) під замком USB=(\d+) без замка\(missed\)=(\d+)")


# ---------------------------------------------------------------- чисті функції аналізу (перевіряються --selftest)
def find_time_gaps(frames, thr=1.5):
    """frames: [(t, name, args)] у порядку приходу. Розрив = два сусідні TIME з паузою > thr, між якими не було STATE не-play
    (пауза/стоп/scan дають законну тишу). Повертає [(t_prev, t_next, тривалість, near_track)], near_track — поруч (±0,5 с)
    був кадр TRACK (зміна треку дає законну паузу відкриття файлу)."""
    gaps = []
    prev_t = None
    for t, name, args in frames:
        if name == "STATE" and len(args) > 1 and args[1] != "play":
            prev_t = None  # не play: тиша TIME законна
        elif name == "TIME":
            if prev_t is not None and t - prev_t > thr:
                gaps.append([prev_t, t, t - prev_t, False])
            prev_t = t
    tracks = [t for t, name, _ in frames if name == "TRACK"]
    for g in gaps:
        g[3] = any(g[0] - 0.5 <= tt <= g[1] + 0.5 for tt in tracks)
    return [tuple(g) for g in gaps]


def find_hb_issues(frames, thr=1.5):
    """HB: (розриви в часі > thr [(t_prev, t_next, dt)], пропуски seq [(a, b)])."""
    hb = [(t, int(args[0])) for t, name, args in frames if name == "HB" and args and args[0].isdigit()]
    gaps = [(a[0], b[0], b[0] - a[0]) for a, b in zip(hb, hb[1:]) if b[0] - a[0] > thr]
    seq = [(a[1], b[1]) for a, b in zip(hb, hb[1:]) if (a[1] + 1) % 65536 != b[1]]
    return gaps, seq


def correlate(gaps, writes, tol=0.3):
    """gaps: [(t_prev, t_next, ...)]; writes: [(t_кінця_запису, dur_s)]. Розрив збігається із записом, якщо кінець запису
    лежить у [t_prev - tol, t_next + tol] (запис, що перекриває інтервал, тривав до t_w і міг зупинити кеш/UART).
    Повертає (збіглося, список (розрив, [t_w...]))."""
    out = []
    hit = 0
    for g in gaps:
        w = [tw for tw, _ in writes if g[0] - tol <= tw <= g[1] + tol]
        out.append((g, w))
        hit += bool(w)
    return hit, out


def counter_delta(samples):
    """samples: значення кумулятивного лічильника по хвилинах. Приріст з урахуванням скидання (значення < попереднього →
    лічильник скинуто, нове значення додається цілком). Повертає (сума приростів, кількість скидань)."""
    total, resets = 0, 0
    for a, b in zip(samples, samples[1:]):
        if b >= a:
            total += b - a
        else:
            total += b
            resets += 1
    return total, resets


def pctl(vals, p):
    if not vals:
        return None
    s = sorted(vals)
    return s[min(len(s) - 1, int(round(p * (len(s) - 1))))]


def summarize(d):
    """d: dict(minutes, elapsed, under, nvs_stats, writes, time_gaps, hb_gaps, hb_seq, ready, boots, left_play, tol, src).
    Повертає (рядки підсумку, код виходу)."""
    L = []
    hours = max(d["elapsed"], 1e-9) / 3600.0
    du, resets = counter_delta(d["under"])
    gaps = d["time_gaps"]
    hit, det = correlate(gaps, d["writes"], d["tol"])
    durs = [x[1] * 1e3 for x in d["writes"]]
    keys = {}
    for k in d.get("write_keys", []):
        keys[k] = keys.get(k, 0) + 1
    L.append("================ M9: довге відтворення (%s) ================" % d["src"])
    L.append("Тривалість: %.1f хв (план %s хв); знімків лічильників: %d" % (d["elapsed"] / 60.0, d["minutes"], len(d["under"])))
    if d["under"]:
        L.append("underrun: початок %d, кінець %d, приріст %d%s → %.1f на годину (виміряно)" % (
            d["under"][0], d["under"][-1], du, " (скидань лічильника: %d)" % resets if resets else "", du / hours))
    else:
        L.append("underrun: немає жодного зразка DBG,decode")
    if d["nvs_stats"]:
        a, b = d["nvs_stats"][0], d["nvs_stats"][-1]
        L.append("NvsGate (DBG,nvs): записів %d → %d (приріст %d), під замком USB %d → %d, без замка %d → %d" % (
            a[0], b[0], b[0] - a[0], a[1], b[1], a[2], b[2]))
    if durs:
        L.append("Записи резюме (рядки прошивки): %d, ключі %s; тривалість мс: p50 %.1f, p95 %.1f, макс %.1f" % (
            len(durs), ", ".join("%s×%d" % kv for kv in sorted(keys.items())) or "?", pctl(durs, 0.5), pctl(durs, 0.95), max(durs)))
    else:
        L.append("Записи резюме: рядків «[rsm] nvs_write» не бачено (збірка не esp32dev_usb_longplay: RSM_TIMING_LOG=0, або реліз, або резюме не пишеться?)")
    trk = sum(1 for g in gaps if g[3])
    L.append("Розриви TIME > 1,5 с: %d (з них поруч зі зміною треку: %d)%s" % (
        len(gaps), trk, "".join("\n   +%.1f с: %.2f с%s" % (g[0] - d["t0"], g[2], " [поруч TRACK]" if g[3] else "") for g in gaps[:20])))
    if gaps:
        L.append("Збіг розривів TIME із записами NVS (±%d мс): %d з %d" % (int(d["tol"] * 1000), hit, len(gaps)))
        for g, w in det[:20]:
            L.append("   розрив +%.1f с (%.2f с): %s" % (g[0] - d["t0"], g[2], ("запис(и) NVS +%s с" % ", +".join("%.2f" % (x - d["t0"]) for x in w)) if w else "записів NVS поруч немає"))
    else:
        L.append("Збіг із записами NVS: розривів TIME немає, збігати нічого")
    L.append("HB: розривів > 1,5 с: %d (макс. %.2f с), пропусків seq: %d" % (
        len(d["hb_gaps"]), max([g[2] for g in d["hb_gaps"]] or [0.0]), len(d["hb_seq"])))
    L.append("Перезавантаження: READY=%d, банер UART0=%d" % (d["ready"], d["boots"]))
    info = []
    if resets:
        info.append("лічильник underrun скидався %d раз(и): приріст рахується з урахуванням скидань" % resets)
    if d["left_play"]:
        info.append("відтворення вийшло зі стану play: %s" % "; ".join(d["left_play"][:5]))
    for i in info:
        L.append("INFO: " + i)
    fails = []
    if d["ready"] or d["boots"]:
        fails.append("перезавантаження (READY=%d, банер=%d)" % (d["ready"], d["boots"]))
    if any(g[2] > 3.0 for g in d["hb_gaps"]):
        fails.append("розрив HB > 3 с")
    if d["left_play"]:
        fails.append("відтворення зупинилось до кінця прогону")
    if fails:
        L.append("FAIL: " + "; ".join(fails))
    L.append("ПІДСУМОК: %s (порогів для underrun і TIME немає — лише виміри)" % ("ПРОВАЛ" if fails else "ПРОГІН ЗАВЕРШЕНО"))
    return L, 1 if fails else 0


# ---------------------------------------------------------------- прогін на залізі
class Run:
    def __init__(self, ser, rx, dbg, args, logf):
        self.ser, self.rx, self.dbg, self.a, self.logf = ser, rx, dbg, args, logf
        self.t0 = time.monotonic()

    def log(self, s):
        print(s, flush=True)
        if self.logf:
            self.logf.write(s + "\n")
            self.logf.flush()

    def send(self, body):
        self.ser.write(make_frame(body))
        self.ser.flush()

    def last(self, name, since=0):
        fr = [f for f in self.rx.since(since) if f.name == name]
        return fr[-1] if fr else None

    def wait_state(self, want, timeout):
        mark = self.rx.count()
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            for f in self.rx.since(mark):
                if f.name == "STATE" and f.args[:2] == want:
                    return True
            time.sleep(0.1)
        return False

    def sample(self):
        under = None
        d = S.parse_decode(self.dbg.query("DBG,decode", r"decode:|\[heap\] \[decode\]", term=r"\[heap\] \[decode\]", timeout=1.5))
        if d:
            under = d["underrun"]
        nvs = None
        for s in self.dbg.query("DBG,nvs", r"nvs:", term=r"nvs: записів", timeout=1.5):
            m = RE_NVS_STAT.search(s)
            if m:
                nvs = tuple(int(x) for x in m.groups())
        return under, nvs

    def collect_writes(self, t_from):
        """(t_кінця, dur_s) і ключі з рядків «[rsm] nvs_write … ok=1» UART0, не раніше t_from."""
        with self.dbg.lock:
            lines = list(self.dbg.lines)
        w, keys = [], []
        for t, s in lines:
            m = RE_NVS_W.search(s)
            if m and m.group(2) == "1" and t >= t_from:
                w.append((t, int(m.group(4)) / 1e6))
                keys.append(m.group(1))
        return w, keys

    def run(self):
        a = self.a
        self.send("SRC,off")
        time.sleep(1.0)
        self.send("GET")
        time.sleep(1.0)
        st = self.last("STATE")
        rep0 = st.args[3] if st and len(st.args) > 3 else None
        self.send("REP,2")
        time.sleep(0.5)
        self.send("SRC,%s" % a.src)
        if not self.wait_state([a.src, "play"], a.start_timeout):
            self.log("Немає STATE,%s,play за %.0f с (немає носія / флешка без mp3?). Кадри: %s" % (
                a.src, a.start_timeout, [f.text() for f in self.rx.since(0) if f.name in ("STATE", "ERR", "MEDIA")][-6:]))
            return None
        t_start = time.monotonic()
        mark0 = self.rx.count()
        boots0 = self.dbg.boots
        under, nvs, nvs_stats = [], [], []
        u, n = self.sample()
        if u is None:
            self.log("DBG,decode без відповіді або без underrun: збірка не діагностична?")
            return None
        under.append(u)
        if n:
            nvs_stats.append(n)
        self.log("Старт: src=%s play, underrun=%s, nvs=%s; прогін %d хв" % (a.src, u, n, a.minutes))
        left_play = []
        minute = 0
        end = t_start + a.minutes * 60.0
        try:
            while time.monotonic() < end:
                time.sleep(min(60.0, max(0.0, end - time.monotonic())))
                minute += 1
                u, n = self.sample()
                if u is not None:
                    under.append(u)
                if n:
                    nvs_stats.append(n)
                stf = self.last("STATE", mark0)
                if stf and stf.args[:2] != [a.src, "play"]:
                    left_play.append("хв %d: %s" % (minute, stf.text()))
                self.log("[хв %2d] underrun=%s nvs=%s HB=%d TIME=%d" % (
                    minute, u, n, sum(1 for f in self.rx.since(mark0) if f.name == "HB"), sum(1 for f in self.rx.since(mark0) if f.name == "TIME")))
                if left_play:
                    break
        finally:
            elapsed = time.monotonic() - t_start
            self.send("SRC,off")
            time.sleep(0.5)
            if rep0 in ("0", "1", "2"):
                self.send("REP,%s" % rep0)
                time.sleep(0.3)
        frames = [(f.t, f.name, f.args) for f in self.rx.since(mark0)]
        gaps = find_time_gaps(frames)
        hb_gaps, hb_seq = find_hb_issues(frames)
        writes, keys = self.collect_writes(t_start)
        return dict(minutes=a.minutes, elapsed=elapsed, under=under, nvs_stats=nvs_stats, writes=writes, write_keys=keys,
                    time_gaps=gaps, hb_gaps=hb_gaps, hb_seq=hb_seq, ready=sum(1 for _, nm, _ in frames if nm == "READY"),
                    boots=self.dbg.boots - boots0, left_play=left_play, tol=a.tol, src=a.src, t0=t_start)


def run_hw(args):
    if S.serial is None:
        print("Потрібен pyserial:  pip install pyserial")
        return 2
    try:
        ser = S.open_port(args.ctl, args.ctl_baud)
        dser = S.open_port(args.dbg, args.dbg_baud)
    except Exception as e:  # noqa: BLE001
        print("Не вдалось відкрити порт: %s" % e)
        return 2
    rx = Rx(ser)
    rx.start()
    dbg = S.Dbg(dser)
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
        d = run.run()
        if d is None:
            return 2
        lines, code = summarize(d)
        for s in lines:
            run.log(s)
        return code
    finally:
        rx.stop_flag = True
        dbg.stop_flag = True
        rx.join(1.0)
        dbg.join(1.0)
        ser.close()
        dser.close()
        if logf:
            logf.close()


# ---------------------------------------------------------------- самотест
def selftest():
    bad = 0

    def chk(title, ok):
        nonlocal bad
        bad += not ok
        print("[%s] %s" % ("ok" if ok else "НЕВІРНО", title))

    # TIME: звичайний ритм 1 с, один розрив 2,2 с, пауза (STATE pause) і розрив біля TRACK
    fr = [(0.0, "TIME", ["1", "200"]), (1.0, "TIME", ["2", "200"]), (3.2, "TIME", ["3", "200"]), (4.2, "TIME", ["4", "200"]),
          (5.0, "STATE", ["usb", "pause", "0", "2"]), (9.0, "TIME", ["4", "200"]),  # пауза → законна тиша, TIME,… при pause
          (9.5, "STATE", ["usb", "play", "0", "2"]), (10.2, "TIME", ["5", "200"]),
          (11.8, "TRACK", ["2", "9"]), (13.5, "TIME", ["0", "180"]), (14.5, "TIME", ["1", "180"])]
    g = find_time_gaps(fr)
    chk("TIME: 2 розриви (2,2 с без треку; 3,3 с із TRACK), пауза не рахується: %s" % [(round(x[2], 2), x[3]) for x in g],
        len(g) == 2 and abs(g[0][2] - 2.2) < 1e-6 and not g[0][3] and g[1][3] and abs(g[1][2] - 3.3) < 1e-6)
    chk("TIME: рівний ритм 1 с → розривів немає", find_time_gaps([(i * 1.0, "TIME", ["0", "0"]) for i in range(20)]) == [])
    # HB
    hb = [(0.0, "HB", ["10"]), (1.0, "HB", ["11"]), (3.1, "HB", ["12"]), (4.1, "HB", ["14"])]
    gg, ss = find_hb_issues(hb)
    chk("HB: розрив 2,1 с і пропуск seq 12→14", len(gg) == 1 and abs(gg[0][2] - 2.1) < 1e-6 and ss == [(12, 14)])
    chk("HB: перехід 65535→0 не пропуск", find_hb_issues([(0.0, "HB", ["65535"]), (1.0, "HB", ["0"])])[1] == [])
    # збіг
    gaps = [(10.0, 12.2, 2.2, False), (50.0, 51.8, 1.8, False)]
    writes = [(12.4, 0.05), (30.0, 0.04)]  # запис закінчився через 0,2 с після кінця розриву → у допуску 0,3
    hit, det = correlate(gaps, writes, 0.3)
    chk("збіг: розрив 1 збігається (запис +0,2 с після кінця), розрив 2 — ні: hit=%d" % hit, hit == 1 and det[0][1] and not det[1][1])
    hit2, _ = correlate([(10.0, 12.2, 2.2, False)], [(12.6, 0.05)], 0.3)
    chk("збіг: запис +0,4 с за межею допуску не рахується", hit2 == 0)
    hit3, _ = correlate([(10.0, 12.2, 2.2, False)], [(9.8, 0.2)], 0.3)
    chk("збіг: запис за 0,2 с до початку розриву рахується", hit3 == 1)
    # лічильник
    chk("underrun: приріст 0,2,5 → 5, без скидань", counter_delta([0, 2, 5]) == (5, 0))
    chk("underrun: 3→7→1→4: +4, скидання (+1), +3 → 8, 1 скидання", counter_delta([3, 7, 1, 4]) == (8, 1))
    chk("pctl", pctl([1, 2, 3, 4, 100], 0.5) == 3 and pctl([], 0.5) is None)
    # парсинг рядків прошивки
    m = RE_NVS_W.search("[123456][I][rsm] nvs_write key=rsm_usb ok=1 n=212 dur_us=3456")
    chk("regex nvs_write", bool(m) and m.groups() == ("rsm_usb", "1", "212", "3456"))
    m = RE_NVS_STAT.search("[1][I][dbg] nvs: записів=100 під замком USB=100 без замка(missed)=0")
    chk("regex DBG,nvs", bool(m) and m.groups() == ("100", "100", "0"))
    chk("parse_decode (underrun=… write_timeout=…)", S.parse_decode(["[1][I][dbg] decode: underrun=3 write_timeout=1"]) == {"underrun": 3, "wto": 1})
    # підсумок: 30 хв, 3 underrun, 180 записів, 1 розрив із збігом
    d = dict(minutes=30, elapsed=1800.0, under=[0, 0, 1, 1, 3], nvs_stats=[(0, 0, 0), (180, 180, 0)],
             writes=[(10.0 * i + 5.0, 0.004 + 0.001 * (i % 3)) for i in range(180)], write_keys=["rsm_usb"] * 180,
             time_gaps=[(103.0, 105.2, 2.2, False)], hb_gaps=[], hb_seq=[], ready=0, boots=0, left_play=[], tol=0.3, src="usb", t0=0.0)
    lines, code = summarize(d)
    txt = "\n".join(lines)
    chk("підсумок: 6,0 underrun/год (3 за 0,5 год), збіг 1 з 1, код 0", "6.0 на годину" in txt and "1 з 1" in txt and code == 0)
    d2 = dict(d, ready=1)
    chk("підсумок: перезавантаження → код 1", summarize(d2)[1] == 1)
    d3 = dict(d, hb_gaps=[(0.0, 3.5, 3.5)])
    chk("підсумок: розрив HB 3,5 с → код 1", summarize(d3)[1] == 1)
    d4 = dict(d, writes=[], write_keys=[], time_gaps=[])
    chk("підсумок без записів і розривів не падає", summarize(d4)[1] == 0)
    for s in lines:
        print("   | " + s)
    # наскрізний прогін Run.run() на імітованих UART1 і UART0 (формат DBG-рядків — за регулярками m5c5_src_stress.py і M9-рядком прошивки)
    code2, txt2 = sim_run()
    chk("наскрізно (імітований модуль, 6 с): код 0, underrun +3, розрив TIME збігся із записом NVS, REP повернуто",
        code2 == 0 and "приріст 3" in txt2 and "1 з 1" in txt2 and "REP,0" in txt2)
    for s in txt2.splitlines():
        print("   | " + s)
    print("САМОТЕСТ: %s" % ("УСПІХ" if not bad else "ПРОВАЛ (%d)" % bad))
    return 1 if bad else 0


def sim_run():
    """Run.run() на FakeSerial: модуль грає з 3-секундною перервою TIME (3,0…5,3 с після старту play) і записом NVS на 4,1 с."""
    import threading
    import release_check as R
    ctl, dsr = R.FakeSerial(), R.FakeSerial()
    stop = threading.Event()
    got_cmds = []
    st = {"src": "off", "play_at": None, "under": 2, "nvs": 0, "rep": "0"}

    def emit(name, *a):
        ctl.dev_put(make_frame(",".join([name] + list(a))))

    def dev():
        t0 = time.monotonic()
        last_hb = last_time = t0
        w_done = set()
        b1 = b0 = b""
        while not stop.is_set():
            now = time.monotonic()
            b1 += ctl.dev_take()
            while b"\n" in b1:
                ln, b1 = b1.split(b"\n", 1)
                if ln.startswith(b"$") and b"*" in ln:
                    body = ln[1:].rpartition(b"*")[0].decode()
                    got_cmds.append(body)
                    if body.startswith("SRC,"):
                        w = body.split(",")[1]
                        st["src"] = w
                        st["play_at"] = None
                        emit("STATE", w, "scan" if w != "off" else "idle", "0", st["rep"])
                        if w != "off":
                            st["play_at"] = now + 0.5
                    elif body == "GET":
                        emit("STATE", st["src"], "idle", "0", st["rep"])
                    elif body.startswith("REP,"):
                        st["rep"] = body.split(",")[1]
            b0 += dsr.dev_take()
            while b"\n" in b0:
                ln, b0 = b0.split(b"\n", 1)
                c = ln.decode().strip()
                ms = int((now - t0) * 1000)
                if c == "DBG,decode":
                    dsr.dev_put(("[%d][I][dbg] decode: underrun=%d write_timeout=0\n[%d][I][heap] [decode] free=1 largest=1\n" % (ms, st["under"], ms)).encode())
                elif c == "DBG,nvs":
                    dsr.dev_put(("[%d][I][dbg] nvs: записів=%d під замком USB=%d без замка(missed)=0\n" % (ms, st["nvs"], st["nvs"])).encode())
            if st["play_at"] and now >= st["play_at"]:
                emit("TRACK", "1", "9")
                emit("STATE", st["src"], "play", "0", st["rep"])
                st["play_at"], st["t_play"] = None, now
                last_time = now
            tp = st.get("t_play")
            if tp and st["src"] != "off":
                rel = now - tp
                for wt in (1.0, 4.1):
                    if rel >= wt and wt not in w_done:
                        w_done.add(wt)
                        st["nvs"] += 1
                        dsr.dev_put(("[%d][I][rsm] nvs_write key=rsm_usb ok=1 n=212 dur_us=4500\n" % int((now - t0) * 1000)).encode())
                if rel >= 5.0:
                    st["under"] = 5  # ще +3 underrun до кінця прогону
            if now - last_hb >= 1.0:
                last_hb = now
                emit("HB", str(int((now - t0)) % 65536))
            if tp and st["src"] == "off":
                st["t_play"] = None
            if tp and st["src"] != "off" and now - last_time >= 1.0:
                last_time = now
                rel = now - tp
                if not (3.0 <= rel < 5.3):
                    emit("TIME", str(int(rel)), "200")
            time.sleep(0.005)

    th = threading.Thread(target=dev, daemon=True)
    th.start()
    args = argparse.Namespace(src="usb", minutes=0.1, tol=0.3, start_timeout=10.0, ctl_baud=0, dbg_baud=0, log=None)
    rx = Rx(ctl)
    rx.start()
    dbg = S.Dbg(dsr)
    dbg.start()
    out = []
    run = Run(ctl, rx, dbg, args, None)
    run.log = lambda s: out.append(s)
    time.sleep(1.5)  # HB
    try:
        d = run.run()
    finally:
        time.sleep(0.5)
        rx.stop_flag = dbg.stop_flag = True
        stop.set()
    if d is None:
        return 2, "\n".join(out)
    lines, code = summarize(d)
    return code, "\n".join(out + lines + ["команди модулю: %s" % got_cmds[-4:]])


def main(argv=None):
    ap = argparse.ArgumentParser(description="M9: довге відтворення usb (контроль sd): underrun, TIME, записи NVS")
    ap.add_argument("--ctl", help="COM-порт USB-UART адаптера на UART1 модуля (921600)")
    ap.add_argument("--dbg", help="COM-порт штатного USB плати (UART0, 460800)")
    ap.add_argument("--minutes", type=float, default=30.0, help="тривалість відтворення, хв (за замовч. 30)")
    ap.add_argument("--src", choices=("usb", "sd"), default="usb", help="джерело (usb — вимір, sd — контроль)")
    ap.add_argument("--tol", type=float, default=0.3, help="допуск збігу розриву TIME із записом NVS, с (за замовч. 0,3)")
    ap.add_argument("--start-timeout", type=float, default=60.0, help="скільки чекати STATE,<src>,play після SRC, с")
    ap.add_argument("--ctl-baud", type=int, default=921600)
    ap.add_argument("--dbg-baud", type=int, default=460800)
    ap.add_argument("--log", help="дублювати вивід у файл")
    ap.add_argument("--selftest", action="store_true", help="перевірка аналізу на синтетичних даних (без портів)")
    args = ap.parse_args(argv)
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:  # noqa: BLE001
        pass
    if args.selftest:
        return selftest()
    if not args.ctl or not args.dbg:
        ap.error("потрібні --ctl COMx (UART1) і --dbg COMy (UART0)")
    return run_hw(args)


if __name__ == "__main__":
    sys.exit(main())

