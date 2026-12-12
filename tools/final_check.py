#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""M10: оркестратор фінальних перевірок релізу медіамодуля (кроки 0–4 з hwcheck_final.md); крок 5 (git) лише друкується.

  python tools/final_check.py --step all [--ctl COM7] [--dbg COM5]
  python tools/final_check.py --step panic|stress|probe|second_phone
  python tools/final_check.py --selftest          (без портів і заліза: розбір логів і логіка PASS/FAIL на синтетичних даних)

Порти: --ctl — UART1 (контракт, 921600, USB-UART адаптер на GPIO32/33, S3 відʼєднано), за замовч. COM7;
       --dbg — UART0 (консоль 460800, штатний USB плати; через нього ж прошиваються діагностичні env), за замовч. COM5.
Сам оркестратор COM-порти НЕ відкриває: усе робить підпроцес по черзі (pio, m9b_bt_switch, m5c5_src_stress, m7b_send, m8_heap_watch),
тож один порт ніколи не відкритий двома процесами. Лог UART0 для кроків panic/stress бере з `--uart0-log` самих скриптів
(вони самі відкривають COM5); окремий tools/uart0_capture.py паралельно НЕ запускати.

Кроки (критерії — у hwcheck_final.md):
  panic         0 + 1: прошивка esp32dev_usb, m9b_bt_switch --iters 1000 --to both: 0 завислих, 0 перезавантажень, 0 PANIC (за UART0-логом)
  stress        2: (діагностична збірка) m5c5_src_stress --cycles 300 --seed 2 --usb-flash: 300/300, min_free >= 8192, стеки >= 1024 Б;
                underrun 1–2 — INFO (фонове), >2 — FAIL
  probe         3: esp32dev_usb_release_probe (free >= 16500) і esp32dev_release_probe (free >= 17200), по 2 прогони по 180 с
  second_phone  4 (необовʼязковий): другий телефон, m5c5_src_stress --cycles 100 --seed 3 --usb-flash
  all           0–4 підряд (крок 4 лише після підтвердження «є другий телефон»), наприкінці — текст кроку 5
Перед кожною перепрошивкою і кожним запуском — підказка й Enter (q — перервати, на запиті прошивки s — пропустити: «вже залито»).
Логи: logs/final_<крок>_<час>.log (вивід підпроцесів повністю), logs/final_<крок>_<час>_uart0.log (UART0 з --uart0-log),
      logs/final_summary_<час>.log (підсумкова таблиця).
Код виходу: 0 — усі виконані ОБОВʼЯЗКОВІ кроки PASS; 1 — є FAIL або нічого не перевірено; 2 — помилка аргументів.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from uart0_capture import МАРКЕРИ  # noqa: E402  (ті самі шаблони PANIC, що й у записувача UART0)

PASS, FAIL, INFO = "PASS", "FAIL", "INFO"

ENV_DIAG = "esp32dev_usb"
PROBES = [("esp32dev_usb_release_probe", 16500), ("esp32dev_release_probe", 17200)]
MIN_FREE_FLOOR = 8192      # крок 2: min_free пристрою, Б
STACK_MIN = 1024           # крок 2: мінімум вільного стека будь-якої задачі, Б
UNDERRUN_BG_MAX = 2        # крок 2: underrun 1–2 у SD — фон (INFO)
PHONE_SHARE_MIN = 0.75     # крок 1: ітерацій «без телефона» не більше чверті (правило hwcheck_M9b), інакше прогін недійсний
PROBE_MIN_SAMPLES = 10     # крок 3: за 180 с очікується ≈18 рядків probe; менше 10 — плата мовчала
BOOT_GRACE_S = 15.0        # банер/rst у перші 15 с UART0-логу — старт прогону, а не перезавантаження посеред нього

GIT_TEXT = [
    'git add -A; git commit -m "<крок>"',
    "git tag <крок>-ok",
    'git tag -a release-<N> -m "media module <fw>, proto <proto>"',
    "git push origin main --tags",
]


class Abort(Exception):
    """Власник натиснув q або закрив stdin."""


class Row:
    def __init__(self, step, what, value, limit, status, mandatory=True):
        self.step, self.what, self.value, self.limit, self.status, self.mandatory = step, what, str(value), str(limit), status, mandatory


# ---------------------------------------------------------------- розбір виводу (чисті функції; перевіряються --selftest)
RE_BOOT = re.compile(r"медіамодуль WROOM")
RE_RST = re.compile(r"rst:0x")
RE_WD = re.compile(r"Task watchdog|сторожа:", re.I)
RE_UART_LINE = re.compile(r"^(?:\d\d:\d\d:\d\d\s+\+|\s*)(\d+(?:\.\d+)?) (.*)$")


def scan_uart0(text):
    """Журнал UART0 (формат m9b/m5c5 `HH:MM:SS +t текст` або uart0_capture ` t текст`) → лічильники аварій."""
    panic_re = next(p for n, p in МАРКЕРИ if n == "PANIC")
    r = {"lines": 0, "panic": 0, "panic_lines": [], "boots": 0, "boots_late": 0, "rst_late": 0, "wd": 0}
    for ln in text.splitlines():
        r["lines"] += 1
        m = RE_UART_LINE.match(ln)
        t, body = (float(m.group(1)), m.group(2)) if m else (None, ln)
        late = t is None or t > BOOT_GRACE_S
        if panic_re.search(body):
            r["panic"] += 1
            if len(r["panic_lines"]) < 3:
                r["panic_lines"].append(ln.strip()[:120])
        if RE_BOOT.search(body):
            r["boots"] += 1
            r["boots_late"] += late
        if RE_RST.search(body):
            r["rst_late"] += late
        if RE_WD.search(body):
            r["wd"] += 1
    r["reboots"] = max(r["boots_late"], r["rst_late"])
    return r


def parse_m9b(text):
    """Підсумок tools/m9b_bt_switch.py. Повертає dict (found=False, якщо підсумку немає)."""
    d = {"found": False}
    m = re.search(r"Ітерацій (\d+), з телефоном (\d+), без телефона (\d+)", text)
    if not m:
        return d
    d.update(found=True, iters=int(m.group(1)), phone=int(m.group(2)), nophone=int(m.group(3)))
    m = re.search(r"Завислих \(STATE не прийшов у межах ліміту\): (\d+)", text)
    d["hung"] = int(m.group(1)) if m else None
    m = re.search(r"Розривів HB > [\d.,]+ с після SRC: (\d+) \| макс\. розрив HB за весь прогін ([\d.,]+) с \| READY посеред прогону: (\d+)", text)
    d["hb_breaks"], d["ready"] = (int(m.group(1)), int(m.group(3))) if m else (None, None)
    d["hb_max"] = m.group(2) if m else "?"
    m = re.search(r"РЕЗУЛЬТАТ: (PASS|FAIL)", text)
    d["result"] = m.group(1) if m else None
    return d


def parse_m5c5(text):
    """Підсумок tools/m5c5_src_stress.py: цикли, min_free пристрою, стеки, underrun, FAIL-рядки."""
    d = {"found": False, "stacks": {}, "fails": [], "minfree": None, "underrun": None, "phase": None, "verdict": None}
    m = re.search(r"Цикли: ok (\d+) / fail (\d+) з (\d+)", text)
    if not m:
        return d
    d.update(found=True, ok=int(m.group(1)), bad=int(m.group(2)), total=int(m.group(3)))
    m = re.search(r"\(б\) min_free пристрою за весь прогін \(DBG,heap наприкінці\): (\S+), поріг (\d+)", text)
    if m and m.group(1).lstrip("-").isdigit():
        d["minfree"] = int(m.group(1))
    m = re.search(r"underrun \(decode, зразків \d+\): макс\. (\S+);", text)
    if m and m.group(1).isdigit():
        d["underrun"] = int(m.group(1))
    m = re.search(r"\(в\) фаза глобального min_free: (\S+)", text)
    d["phase"] = m.group(1) if m else None
    lines = text.splitlines()
    for i, ln in enumerate(lines):
        if ln.startswith("Стеки (мін. вільно"):
            for nxt in lines[i + 1:]:
                mm = re.match(r"^\s+(\S+)\s+(-?\d+)\s+(-?\d+)\s+(-?\d+)\s*$", nxt)
                if not mm:
                    break
                d["stacks"][mm.group(1)] = int(mm.group(3))  # найгірше (мін. вільно)
    in_fail = False
    for ln in lines:
        if ln.strip() == "FAIL:":
            in_fail = True
            continue
        if in_fail:
            if ln.startswith("  - "):
                d["fails"].append(ln[4:].strip())
            elif not ln.strip() or ln.startswith("INFO"):
                in_fail = False
    for f in d["fails"]:  # underrun із блоку FAIL (якщо рядка «underrun (decode …)» нема)
        mm = re.fullmatch(r"underrun=(\d+)", f)
        if mm:
            d["underrun"] = max(d["underrun"] or 0, int(mm.group(1)))
    m = re.search(r"ПІДСУМОК: (УСПІХ|ПРОВАЛ)", text)
    d["verdict"] = m.group(1) if m else None
    return d


def parse_probe(text):
    """Підсумок tools/m8_heap_watch.py."""
    m = re.search(r"ПІДСУМОК: зразків (\d+) \| free мін/медіана/макс (\d+)/(\d+)/(\d+) \| largest мін (\d+) \| min_free пристрою (\d+)", text)
    if not m:
        return {"found": False}
    n, fmin, fmed, fmax, lmin, mf = (int(x) for x in m.groups())
    return {"found": True, "n": n, "fmin": fmin, "fmed": fmed, "fmax": fmax, "lmin": lmin, "minfree": mf}


# ---------------------------------------------------------------- оцінка (PASS/FAIL/INFO)
def eval_panic(step, m9b, uart0, iters_expected, rc, uart0_path=""):
    rows = []
    if not m9b["found"]:
        return [Row(step, "підсумок m9b_bt_switch", "немає (код %s)" % rc, "є", FAIL)]
    rows.append(Row(step, "ітерацій виконано", "%d з %d" % (m9b["iters"], iters_expected), "= %d" % iters_expected,
                    PASS if m9b["iters"] == iters_expected else FAIL))
    share = m9b["phone"] / m9b["iters"] if m9b["iters"] else 0.0
    rows.append(Row(step, "ітерацій з телефоном", "%d (%.0f%%)" % (m9b["phone"], share * 100), ">= %d%%" % int(PHONE_SHARE_MIN * 100),
                    PASS if share >= PHONE_SHARE_MIN else FAIL))
    hung = m9b["hung"]
    rows.append(Row(step, "завислих ітерацій", "?" if hung is None else hung, 0, PASS if hung == 0 else FAIL))
    if uart0 is None:
        rows.append(Row(step, "перезавантажень (READY / банер UART0)", "UART0-лог відсутній: %s" % uart0_path, 0, FAIL))
        rows.append(Row(step, "PANIC у UART0-логу", "лог відсутній", 0, FAIL))
        return rows
    ready = m9b["ready"] or 0
    rb = max(ready, uart0["reboots"])
    rows.append(Row(step, "перезавантажень (READY / банер UART0)", "%d (READY %d, банер/rst пізніше %.0f с: %d)" % (
        rb, ready, BOOT_GRACE_S, uart0["reboots"]), 0, PASS if rb == 0 else FAIL))
    rows.append(Row(step, "PANIC у UART0-логу", "%d рядків із %d" % (uart0["panic"], uart0["lines"]) +
                    ((": " + uart0["panic_lines"][0][:70]) if uart0["panic_lines"] else ""), 0, PASS if uart0["panic"] == 0 else FAIL))
    if uart0["lines"] == 0:
        rows.append(Row(step, "UART0-лог не порожній", "0 рядків", "> 0", FAIL))
    rows.append(Row(step, "розриви HB > 3 с після SRC", "%s (макс. %s с)" % (m9b["hb_breaks"], m9b["hb_max"]), "—", INFO))
    rows.append(Row(step, "рядки сторожі в UART0", uart0["wd"], "—", INFO))
    return rows


def eval_stress(step, p, cycles_expected, rc, mandatory=True):
    R = lambda what, value, limit, status: Row(step, what, value, limit, status, mandatory)  # noqa: E731
    if not p["found"]:
        return [R("підсумок m5c5_src_stress", "немає (код %s)" % rc, "є", FAIL)]
    rows = [R("цикли ok", "%d/%d" % (p["ok"], p["total"]), "%d/%d" % (cycles_expected, cycles_expected),
              PASS if (p["ok"] == cycles_expected and p["total"] == cycles_expected and p["bad"] == 0) else FAIL)]
    mf = p["minfree"]
    rows.append(R("min_free пристрою, Б", "?" if mf is None else mf, ">= %d" % MIN_FREE_FLOOR, PASS if (mf is not None and mf >= MIN_FREE_FLOOR) else FAIL))
    if p["stacks"]:
        name, worst = min(p["stacks"].items(), key=lambda kv: kv[1])
        rows.append(R("мін. вільно стека, Б", "%d (%s; задач %d)" % (worst, name, len(p["stacks"])), ">= %d" % STACK_MIN, PASS if worst >= STACK_MIN else FAIL))
    else:
        rows.append(R("мін. вільно стека, Б", "таблиці стеків немає", ">= %d" % STACK_MIN, FAIL))
    u = p["underrun"]
    if u is None:
        rows.append(R("underrun (SD, decode)", "н/д", "1–%d фон; >%d FAIL" % (UNDERRUN_BG_MAX, UNDERRUN_BG_MAX), INFO))
    else:
        rows.append(R("underrun (SD, decode)", u, "1–%d фон; >%d FAIL" % (UNDERRUN_BG_MAX, UNDERRUN_BG_MAX),
                      PASS if u == 0 else (INFO if u <= UNDERRUN_BG_MAX else FAIL)))
    skip = re.compile(r"underrun=\d+|min_free пристрою|стек |цикли з FAIL")  # ці FAIL m5c5 уже мають власні рядки вище
    other = [f for f in p["fails"] if not skip.match(f)]
    rows.append(R("інші FAIL m5c5 (heap, READY, HB, мʼют…)", "%d%s" % (len(other), (": " + other[0][:80]) if other else ""), 0, PASS if not other else FAIL))
    if p["phase"]:
        rows.append(R("фаза глобального min_free", p["phase"], "—", INFO))
    return rows


def eval_probe(step, label, p, thr, rc):
    if not p["found"]:
        return [Row(step, "%s: підсумок m8_heap_watch" % label, "немає (код %s)" % rc, "є", FAIL)]
    return [
        Row(step, "%s: free мін, Б" % label, p["fmin"], ">= %d" % thr, PASS if p["fmin"] >= thr else FAIL),
        Row(step, "%s: зразків probe" % label, p["n"], ">= %d" % PROBE_MIN_SAMPLES, PASS if p["n"] >= PROBE_MIN_SAMPLES else FAIL),
        Row(step, "%s: медіана free / largest мін / min_free" % label, "%d / %d / %d" % (p["fmed"], p["lmin"], p["minfree"]), "—", INFO),
    ]


def overall_code(rows):
    """0 — є хоч один обовʼязковий PASS і жоден обовʼязковий не FAIL; інакше 1 (лише INFO = нічого не перевірено)."""
    mand = [r for r in rows if r.mandatory]
    return 0 if any(r.status == PASS for r in mand) and not any(r.status == FAIL for r in mand) else 1


def format_table(rows):
    head = ("Крок", "Показник", "Значення", "Поріг", "Статус")
    body = [(r.step + ("" if r.mandatory else "*"), r.what, r.value, r.limit, r.status) for r in rows]
    w = [max(len(x[i]) for x in [head] + body) for i in range(5)]
    line = lambda c: "  ".join(c[i].ljust(w[i]) for i in range(5)).rstrip()  # noqa: E731
    out = [line(head), "  ".join("-" * x for x in w)] + [line(b) for b in body]
    if any(not r.mandatory for r in rows):
        out.append("* необовʼязковий крок: не впливає на код виходу")
    return out


# ---------------------------------------------------------------- побудова команд (аргументи — з коду скриптів у tools/)
def py(script):
    return [sys.executable, os.path.join(HERE, script)]


def cmd_flash(pio, env, dbg):
    return [pio, "run", "-e", env, "-t", "upload", "--upload-port", dbg]


def cmd_m9b(a, uart0_path):
    return py("m9b_bt_switch.py") + ["--ctl", a.ctl, "--dbg", a.dbg, "--iters", str(a.iters), "--to", a.to, "--uart0-log", uart0_path]


def cmd_m5c5(a, cycles, seed, uart0_path):
    return py("m5c5_src_stress.py") + ["--ctl", a.ctl, "--dbg", a.dbg, "--cycles", str(cycles), "--seed", str(seed), "--usb-flash", "--uart0-log", uart0_path]


def cmd_bt_on(a):
    return py("m7b_send.py") + [a.ctl, "SRC,bt", "--wait", "3"]


def cmd_heap(a, thr):
    return py("m8_heap_watch.py") + ["--port", a.dbg, "--secs", str(a.probe_secs), "--need-free", str(thr)]


# ---------------------------------------------------------------- виконання
class Orch:
    def __init__(self, a, ask=input):
        self.a, self.ask = a, ask
        self.rows = []
        self.last_flash = None
        self.busy = set()
        self.stamp = time.strftime("%Y%m%d_%H%M%S")
        os.makedirs(a.logs_dir, exist_ok=True)

    def path(self, step, suffix=""):
        return os.path.join(self.a.logs_dir, "final_%s_%s%s.log" % (step, self.stamp, suffix))

    def prompt(self, text, extra=""):
        """Підказка + Enter; повертає введений рядок (нижній регістр). q або EOF — Abort."""
        print("\n>>> " + text.replace("\n", "\n    "))
        try:
            ans = self.ask("    [Enter — далі, q — перервати%s] " % extra).strip().lower()
        except EOFError:
            raise Abort("stdin закрито")
        if ans == "q":
            raise Abort("перервано користувачем")
        return ans

    def run_child(self, cmd, logf, ports=()):
        """Запускає підпроцес, дублює вивід у консоль і лог. Повертає (код, текст). Порт не віддається двом процесам одночасно."""
        ports = {p.upper() for p in ports}
        if self.busy & ports:
            raise RuntimeError("порт %s уже зайнятий іншим підпроцесом" % ",".join(sorted(self.busy & ports)))
        self.busy |= ports
        logf.write("\n===== команда: %s =====\n" % " ".join(cmd))
        logf.flush()
        print("\n$ " + " ".join(cmd), flush=True)
        env = dict(os.environ, PYTHONIOENCODING="utf-8", PYTHONUNBUFFERED="1")
        chunks = []
        try:
            try:
                p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
            except OSError as e:
                msg = "не вдалось запустити %s: %s\n" % (cmd[0], e)
                print(msg, end="")
                logf.write(msg)
                return 127, msg
            try:
                for raw in iter(p.stdout.readline, b""):
                    s = raw.decode("utf-8", "replace")
                    sys.stdout.write(s)
                    sys.stdout.flush()
                    logf.write(s)
                    logf.flush()
                    chunks.append(s)
                rc = p.wait()
            except KeyboardInterrupt:
                p.terminate()
                try:
                    p.wait(5)
                except subprocess.TimeoutExpired:
                    p.kill()
                raise
            logf.write("===== код виходу: %d =====\n" % rc)
            return rc, "".join(chunks)
        finally:
            self.busy -= ports

    def ensure_flash(self, env, logf, step):
        """Прошиває env через --dbg (COM5), якщо ця збірка ще не залита в цьому запуску. Повертає True, якщо можна працювати далі."""
        if self.last_flash == env:
            return True
        ans = self.prompt("Прошивка збірки %s через %s.\nЗакрий монітор і всі скрипти на %s (COM-порт одному процесу). Плата в режимі прошивки сама "
                          "(за потреби тримай BOOT).\nEnter — прошити; s — пропустити (збірка вже залита)." % (env, self.a.dbg, self.a.dbg), extra=", s — пропустити")
        if ans == "s":
            self.last_flash = env
            self.rows.append(Row(step, "прошивка %s" % env, "пропущено власником", "—", INFO))
            return True
        pio = shutil.which(self.a.pio) or self.a.pio
        rc, _ = self.run_child(cmd_flash(pio, env, self.a.dbg), logf, ports=[self.a.dbg])
        ok = rc == 0
        self.rows.append(Row(step, "прошивка %s" % env, "код %d" % rc, "0", PASS if ok else FAIL))
        if ok:
            self.last_flash = env
            print("Плата перезавантажується після прошивки; зачекай ≈5 с.")
            time.sleep(5)
        return ok

    # ---- кроки
    def step_panic(self):
        a, step = self.a, "panic"
        with open(self.path(step), "w", encoding="utf-8") as logf:
            if not self.ensure_flash(ENV_DIAG, logf, step):
                return
            self.prompt("Крок 1 (пошук PANIC). Умови: телефон спарений, ПІДКЛЮЧЕНИЙ і ГРАЄ музику; велика флешка в гнізді CH376S; адаптер UART1 на %s, "
                        "S3 відʼєднано; монітор %s закрито.\nПрогін %d ітерацій триває кілька годин; UART0 пишеться у %s." % (
                            a.ctl, a.dbg, a.iters, self.path(step, "_uart0")))
            u0 = self.path(step, "_uart0")
            rc, out = self.run_child(cmd_m9b(a, u0), logf, ports=[a.ctl, a.dbg])
            text = None
            if os.path.exists(u0):
                with open(u0, encoding="utf-8", errors="replace") as f:
                    text = f.read()
            self.rows += eval_panic(step, parse_m9b(out), scan_uart0(text) if text is not None else None, a.iters, rc, u0)

    def stress_block(self, step, cycles, seed, mandatory):
        a = self.a
        with open(self.path(step), "w", encoding="utf-8") as logf:
            if not self.ensure_flash(ENV_DIAG, logf, step):
                return
            who = "ПЕРШИЙ телефон" if mandatory else "ДРУГИЙ телефон (перший вимкни/забудь на ньому BT)"
            self.prompt("Скинь плату кнопкою EN (min_free рахується від старту й не скидається, тож після попереднього кроку мусить бути чистий старт).\n"
                        "Підключи %s, BT-музика доступна; велика флешка в гнізді; монітор %s закрито.\n"
                        "Запуск m5c5: %d циклів, --seed %d." % (who, a.dbg, cycles, seed))
            u0 = self.path(step, "_uart0")
            rc, out = self.run_child(cmd_m5c5(a, cycles, seed, u0), logf, ports=[a.ctl, a.dbg])
            self.rows += eval_stress(step, parse_m5c5(out), cycles, rc, mandatory)

    def step_stress(self):
        self.stress_block("stress", self.a.cycles, self.a.seed, True)

    def step_second_phone(self):
        self.stress_block("second_phone", self.a.second_cycles, self.a.second_seed, False)

    def step_probe(self):
        a, step = self.a, "probe"
        with open(self.path(step), "w", encoding="utf-8") as logf:
            for env, thr in PROBES:
                if not self.ensure_flash(env, logf, step):
                    return
                for run in range(1, a.probe_runs + 1):
                    label = "%s #%d" % (env.replace("esp32dev_", ""), run)
                    self.prompt("Крок 3, %s, прогін %d з %d. Скинь плату (EN). Телефон спарений, BT на ньому ввімкнено.\n"
                                "Далі скрипт надішле SRC,bt по UART1 (%s), ти підключиш телефон і запустиш музику; після цього Enter — "
                                "%d с збору рядків probe free=… з %s." % (env, run, a.probe_runs, a.ctl, a.probe_secs, a.dbg))
                    self.run_child(cmd_bt_on(a), logf, ports=[a.ctl])
                    self.prompt("Телефон підключено до модуля і музика ГРАЄ? Монітор %s закрито." % a.dbg)
                    rc, out = self.run_child(cmd_heap(a, thr), logf, ports=[a.dbg])
                    self.rows += eval_probe(step, label, parse_probe(out), thr, rc)

    def run(self, step):
        plan = {"panic": [self.step_panic], "stress": [self.step_stress], "probe": [self.step_probe],
                "second_phone": [self.step_second_phone],
                "all": [self.step_panic, self.step_stress, self.step_probe]}[step]
        try:
            for fn in plan:
                fn()
            if step == "all":
                ans = self.prompt("Крок 4 (необовʼязковий): чи є другий телефон? Enter — так, n — пропустити.", extra=", n — пропустити")
                if ans == "n":
                    self.rows.append(Row("second_phone", "другий телефон", "пропущено", "—", INFO, mandatory=False))
                else:
                    self.step_second_phone()
        except Abort as e:
            self.rows.append(Row(step, "перервано", str(e), "—", FAIL))
        except KeyboardInterrupt:
            self.rows.append(Row(step, "перервано", "Ctrl+C", "—", FAIL))
        return self.finish(step)

    def finish(self, step):
        code = overall_code(self.rows)
        table = format_table(self.rows)
        print("\n================ M10: підсумок фінальних перевірок ================")
        for ln in table:
            print(ln)
        print("ПІДСУМОК: %s (код виходу %d)" % ("УСІ ОБОВʼЯЗКОВІ КРОКИ PASS" if code == 0 else "Є FAIL або нічого не перевірено", code))
        with open(self.path("summary"), "w", encoding="utf-8") as f:
            f.write("\n".join(table) + "\nкод виходу %d\n" % code)
        if step == "all":
            print("\nКрок 5 (теги й коміт) — виконай сам, оркестратор git не запускає%s:" % ("" if code == 0 else " (лише після того, як усе PASS)"))
            for g in GIT_TEXT:
                print("  " + g)
        return code


# ---------------------------------------------------------------- самотест (без портів)
M9B_GOOD = """[  1] sd  ОК  STATE за 0.40 с, макс. розрив HB 1.00 с

================ M9b: підсумок стресу bt -> sd/usb ================
Ітерацій 1000, з телефоном 962, без телефона 38 | прогін 9000 с
Завислих (STATE не прийшов у межах ліміту): 0
Розривів HB > 3.0 с після SRC: 0 | макс. розрив HB за весь прогін 1.20 с | READY посеред прогону: 0
РЕЗУЛЬТАТ: PASS
"""
M9B_HUNG = M9B_GOOD.replace("Завислих (STATE не прийшов у межах ліміту): 0", "Завислих (STATE не прийшов у межах ліміту): 2 — №17, 301").replace("РЕЗУЛЬТАТ: PASS", "РЕЗУЛЬТАТ: FAIL")
M9B_READY = M9B_GOOD.replace("READY посеред прогону: 0", "READY посеред прогону: 1")
M9B_FEWPHONE = M9B_GOOD.replace("з телефоном 962, без телефона 38", "з телефоном 400, без телефона 600")
M9B_SHORT = M9B_GOOD.replace("Ітерацій 1000", "Ітерацій 640")
U0_CLEAN = ("10:00:00 +0.010 [1][I][main] медіамодуль WROOM fw=1.0.0 proto=4\n10:00:05 +5.000 STATE,bt,play\n"
            "10:20:00 +1200.500 [E][heap] probe free=17000 largest=16000 min_free=9000\n")
U0_PANIC = U0_CLEAN + "10:30:00 +1800.100 Guru Meditation Error: Core  1 panic'ed (LoadProhibited)\n10:30:00 +1800.101 Backtrace: 0x400d1234:0x3ffb0000\n"
U0_LATE_BOOT = U0_CLEAN + "10:40:00 +2400.000 [2][I][main] медіамодуль WROOM fw=1.0.0 proto=4\n"

M5C5_TMPL = """================ M5c5: підсумок стресу SRC ================
Цикли: ok {ok} / fail {bad} з 300 | прогін 3600 с | seed=2 | пул=bt,sd,usb,off
Перезавантаження: READY=0, банер UART0=0 | HB: 3600 кадрів, макс. розрив 1.10 с, пропусків seq 0
Heap по джерелах (Б):  ключ        n   free_base free_min dFree | largest_base largest_min dLargest
   sd            31      24976    24852    124 |        23000       22000     1000
   (а) мін. спостережений у станах (контрольні точки, усталений heap; НЕ min_free): free=17808, largest=16372
   (б) min_free пристрою за весь прогін (DBG,heap наприкінці): {mf}, поріг 8192 → {mfv}
   (в) фаза глобального min_free: scan-peak (min_free 9056 Б; src=usb pres=present; за 179 мс до цього — остання відмічена фаза)
underrun (decode, зразків 31): макс. {un}; write_timeout макс. 0
Стеки (мін. вільно, Б):  задача      база  найгірше  просідання
   BTC_TASK       6700      6650         50
   app            5200      5100        100
   link_tx        2100      {stk}         80
   mp3            3000      2972         28
Пороги heap: free >= 20480 (sd, off), >= 15360 (bt з телефоном), >= 15360 (bt без телефону, usb); largest >= 12288 (усі стани)
{fail}
ПІДСУМОК: {verdict}
"""


def m5c5_text(ok=300, mf=9056, stk=2020, un=0, extra_fail=None):
    fails = []
    if mf < MIN_FREE_FLOOR:
        fails.append("min_free пристрою %d Б < 8192 Б (поріг --min-free-floor)" % mf)
    if stk < STACK_MIN:
        fails.append("стек link_tx: мін. вільно %d Б < 1024 Б" % stk)
    if un:
        fails.append("underrun=%d" % un)
    if ok != 300:
        fails.append("цикли з FAIL: %d" % (300 - ok))
    fails += extra_fail or []
    block = ("\nFAIL:\n" + "\n".join("  - " + f for f in fails) + "\n\nINFO (не впливає на результат):\n  - heap[sd]: одиничне просідання free на 1400 Б") if fails else ""
    return M5C5_TMPL.format(ok=ok, bad=300 - ok, mf=mf, mfv="PASS" if mf >= 8192 else "FAIL", un=un, stk=stk, fail=block,
                            verdict="УСПІХ" if not fails else "ПРОВАЛ (%d)" % len(fails))


def probe_text(fmin=17100, n=18):
    return ("   9.8 c  free=%d largest=16372 min_free=10480\nПІДСУМОК: зразків %d | free мін/медіана/макс %d/%d/%d | largest мін 16000 | min_free пристрою 10480\n"
            "Нижче порогу 16500: 0 з %d зразків\n" % (fmin, n, fmin, fmin + 200, fmin + 900, n))


def selftest():
    bad = 0

    def chk(title, cond, extra=""):
        nonlocal bad
        bad += not cond
        print("[%s] %s%s" % ("ok" if cond else "НЕВІРНО", title, (" | " + extra) if extra else ""))

    def code_of(rows):
        return overall_code(rows)

    def st(rows, what):
        return next(r.status for r in rows if r.what.startswith(what))

    # --- крок panic
    clean, pan, late = scan_uart0(U0_CLEAN), scan_uart0(U0_PANIC), scan_uart0(U0_LATE_BOOT)
    rows = eval_panic("panic", parse_m9b(M9B_GOOD), clean, 1000, 0)
    chk("panic: чистий прогін → усі обовʼязкові PASS, код 0", code_of(rows) == 0, "рядків %d" % len(rows))
    chk("panic: банер на +0,01 с (старт) не вважається перезавантаженням", clean["reboots"] == 0 and clean["boots"] == 1)
    rows = eval_panic("panic", parse_m9b(M9B_GOOD), pan, 1000, 0)
    chk("panic: у UART0-логу Guru Meditation + Backtrace → FAIL, код 1", st(rows, "PANIC") == FAIL and code_of(rows) == 1 and pan["panic"] == 2)
    chk("panic: m9b каже PASS, але PANIC у логу → усе одно код 1 (лог головніший)", parse_m9b(M9B_GOOD)["result"] == "PASS" and code_of(rows) == 1)
    rows = eval_panic("panic", parse_m9b(M9B_HUNG), clean, 1000, 1)
    chk("panic: 2 завислі → FAIL", st(rows, "завислих") == FAIL and code_of(rows) == 1)
    rows = eval_panic("panic", parse_m9b(M9B_READY), clean, 1000, 1)
    chk("panic: READY посеред прогону → FAIL перезавантаження", st(rows, "перезавантажень") == FAIL and code_of(rows) == 1)
    rows = eval_panic("panic", parse_m9b(M9B_GOOD), late, 1000, 0)
    chk("panic: пізній банер у UART0 (m9b не бачив READY) → FAIL перезавантаження", late["reboots"] == 1 and st(rows, "перезавантажень") == FAIL)
    rows = eval_panic("panic", parse_m9b(M9B_FEWPHONE), clean, 1000, 0)
    chk("panic: понад чверть ітерацій без телефона → FAIL (прогін недійсний)", st(rows, "ітерацій з телефоном") == FAIL and code_of(rows) == 1)
    rows = eval_panic("panic", parse_m9b(M9B_SHORT), clean, 1000, 0)
    chk("panic: виконано 640 з 1000 → FAIL", st(rows, "ітерацій виконано") == FAIL)
    rows = eval_panic("panic", parse_m9b(M9B_GOOD), None, 1000, 0, "logs/x_uart0.log")
    chk("panic: UART0-лог відсутній → FAIL (логи мають зберігатись)", st(rows, "PANIC") == FAIL and code_of(rows) == 1)
    rows = eval_panic("panic", parse_m9b("Traceback...\n"), clean, 1000, 2)
    chk("panic: m9b не дав підсумку (код 2) → FAIL", code_of(rows) == 1 and not parse_m9b("x")["found"])
    # формат uart0_capture (без HH:MM:SS і плюса)
    cap = scan_uart0("    0.100 [1][I][main] медіамодуль WROOM fw=1.0.0 proto=4\n  400.000 rst:0x3 (SW_RESET)\n  401.000 abort() was called at PC 0x400\n")
    chk("panic: формат uart0_capture: rst:0x на 400 с і abort() розпізнано", cap["rst_late"] == 1 and cap["panic"] == 1)

    # --- крок stress
    p = parse_m5c5(m5c5_text())
    rows = eval_stress("stress", p, 300, 0)
    chk("stress: 300/300, min_free 9056, стеки ≥1024 → PASS, код 0", code_of(rows) == 0 and p["minfree"] == 9056 and len(p["stacks"]) == 4,
        "стеки: %s" % p["stacks"])
    rows = eval_stress("stress", parse_m5c5(m5c5_text(mf=7900)), 300, 1)
    chk("stress: min_free 7900 < 8192 → FAIL, код 1", st(rows, "min_free") == FAIL and code_of(rows) == 1)
    rows = eval_stress("stress", parse_m5c5(m5c5_text(mf=8192)), 300, 0)
    chk("stress: min_free рівно 8192 → PASS (поріг нестрогий)", st(rows, "min_free") == PASS)
    rows = eval_stress("stress", parse_m5c5(m5c5_text(stk=900)), 300, 1)
    chk("stress: стек 900 Б < 1024 → FAIL", st(rows, "мін. вільно стека") == FAIL and code_of(rows) == 1)
    rows = eval_stress("stress", parse_m5c5(m5c5_text(ok=299)), 300, 1)
    chk("stress: 299/300 → FAIL", st(rows, "цикли") == FAIL and code_of(rows) == 1)
    rows = eval_stress("stress", parse_m5c5(m5c5_text(un=2)), 300, 1)
    chk("stress: underrun=2 (m5c5 сам дає ПРОВАЛ, код 1) → INFO, оркестратор PASS, код 0",
        st(rows, "underrun") == INFO and st(rows, "інші FAIL") == PASS and code_of(rows) == 0 and parse_m5c5(m5c5_text(un=2))["verdict"] == "ПРОВАЛ")
    rows = eval_stress("stress", parse_m5c5(m5c5_text(un=1)), 300, 1)
    chk("stress: underrun=1 → INFO", st(rows, "underrun") == INFO and code_of(rows) == 0)
    rows = eval_stress("stress", parse_m5c5(m5c5_text(un=3)), 300, 1)
    chk("stress: underrun=3 (>2) → FAIL", st(rows, "underrun") == FAIL and code_of(rows) == 1)
    rows = eval_stress("stress", parse_m5c5(m5c5_text(extra_fail=["READY посеред прогону: 1 (перезавантаження)"])), 300, 1)
    chk("stress: інший FAIL m5c5 (READY посеред прогону) → FAIL", st(rows, "інші FAIL") == FAIL and code_of(rows) == 1)
    rows = eval_stress("stress", parse_m5c5("Traceback\n"), 300, 2)
    chk("stress: підсумку немає → FAIL", code_of(rows) == 1)
    rows = eval_stress("second_phone", parse_m5c5(m5c5_text(mf=7000)), 100, 1, mandatory=False)
    chk("second_phone: FAIL необовʼязкового кроку не міняє код виходу", any(r.status == FAIL for r in rows) and code_of(rows + eval_stress("stress", p, 300, 0)) == 0)

    # --- крок probe
    rows = eval_probe("probe", "usb_release_probe #1", parse_probe(probe_text(17100)), 16500, 0)
    chk("probe: free мін 17100 ≥ 16500 → PASS", code_of(rows) == 0)
    rows = eval_probe("probe", "usb_release_probe #1", parse_probe(probe_text(16400)), 16500, 1)
    chk("probe: free мін 16400 < 16500 → FAIL", st(rows, "usb_release_probe #1: free мін") == FAIL and code_of(rows) == 1)
    rows = eval_probe("probe", "release_probe #1", parse_probe(probe_text(17100)), 17200, 1)
    chk("probe: free мін 17100 < 17200 (без USB) → FAIL", code_of(rows) == 1)
    rows = eval_probe("probe", "release_probe #2", parse_probe(probe_text(17300)), 17200, 0)
    chk("probe: free мін 17300 ≥ 17200 → PASS", code_of(rows) == 0)
    rows = eval_probe("probe", "x", parse_probe(probe_text(17500, n=3)), 16500, 0)
    chk("probe: лише 3 зразки → FAIL (плата мовчала)", st(rows, "x: зразків") == FAIL)
    rows = eval_probe("probe", "x", parse_probe("Зразків немає: плата мовчить"), 16500, 2)
    chk("probe: зразків немає (код 2) → FAIL", code_of(rows) == 1)

    # --- загальне
    chk("код виходу: порожній набір рядків → 1 (нічого не перевірено)", overall_code([]) == 1)
    chk("код виходу: лише INFO → 1", overall_code([Row("p", "x", 1, "—", INFO)]) == 1)
    tbl = format_table(eval_panic("panic", parse_m9b(M9B_GOOD), pan, 1000, 0) + eval_stress("second_phone", p, 300, 0, mandatory=False))
    print("\n".join("    " + t for t in tbl))
    chk("таблиця: заголовок, роздільник, зірочка для необовʼязкового", tbl[0].startswith("Крок") and "second_phone*" in "\n".join(tbl) and "необовʼязковий" in tbl[-1])

    # --- підпроцес: tee у лог, код виходу, відсутня команда, захист порту
    with tempfile.TemporaryDirectory() as d:
        a = argparse.Namespace(logs_dir=d)
        o = Orch(a, ask=lambda s: "")
        with open(os.path.join(d, "t.log"), "w", encoding="utf-8") as lf:
            rc, out = o.run_child([sys.executable, "-c", "import sys;print('Ітерацій 5, з телефоном 5, без телефона 0');sys.exit(3)"], lf, ports=["COM7", "COM5"])
            rc2, out2 = o.run_child(["/nonexistent/pio_xyz", "run"], lf)
            o.busy = {"COM5"}
            try:
                o.run_child([sys.executable, "-c", "pass"], lf, ports=["com5"])
                guarded = False
            except RuntimeError:
                guarded = True
            o.busy = set()
        txt = open(os.path.join(d, "t.log"), encoding="utf-8").read()
        chk("підпроцес: код виходу 3 і текст дублюються в лог", rc == 3 and "Ітерацій 5" in out and "Ітерацій 5" in txt and "код виходу: 3" in txt)
        chk("підпроцес: відсутній виконуваний файл → код 127 без падіння", rc2 == 127)
        chk("підпроцес: той самий COM-порт (будь-який регістр) двом процесам не віддається", guarded and not o.busy)
        # prompt: q → Abort, EOF → Abort
        o2 = Orch(a, ask=lambda s: "q")
        try:
            o2.prompt("тест")
            ab = False
        except Abort:
            ab = True
        def eof(_):
            raise EOFError
        o3 = Orch(a, ask=eof)
        try:
            o3.prompt("тест")
            ab2 = False
        except Abort:
            ab2 = True
        chk("підказка: q і закритий stdin → Abort", ab and ab2)

    # --- аргументи викликаних скриптів збігаються з їхнім кодом (add_argument у сусідніх файлах)
    def flags_in(script):
        fp = os.path.join(HERE, script)
        if not os.path.exists(fp):
            return None
        with open(fp, encoding="utf-8", errors="replace") as f:
            return set(re.findall(r"add_argument\(\s*[\"']([^\"']+)[\"']", f.read()))
    ns = argparse.Namespace(ctl="COM7", dbg="COM5", iters=1000, to="both", probe_secs=180, cycles=300, seed=2)
    need = {"m9b_bt_switch.py": cmd_m9b(ns, "u.log"), "m5c5_src_stress.py": cmd_m5c5(ns, 300, 2, "u.log"),
            "m8_heap_watch.py": cmd_heap(ns, 16500), "m7b_send.py": cmd_bt_on(ns)}
    for script, cmd in need.items():
        fl = flags_in(script)
        if fl is None:
            print("[пропущено] %s: файла немає поруч (перевірка прапорців лише в репозиторії)" % script)
            continue
        used = {x for x in cmd[2:] if x.startswith("--")}
        if script == "m7b_send.py":
            used |= {"port"}
        miss = used - fl
        chk("прапорці %s є в його add_argument: %s" % (script, " ".join(sorted(used))), not miss, ("НЕМАЄ: %s" % sorted(miss)) if miss else "")
    fl = flags_in("m9b_bt_switch.py")
    if fl is not None:
        src = open(os.path.join(HERE, "m9b_bt_switch.py"), encoding="utf-8", errors="replace").read()
        chk("m9b --to приймає значення both", bool(re.search(r'"--to".*choices=\(\s*"sd",\s*"usb",\s*"both"\s*\)', src)))
    print("САМОТЕСТ: %s" % ("УСПІХ" if not bad else "ПРОВАЛ (%d)" % bad))
    return 1 if bad else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description="M10: оркестратор фінальних перевірок релізу (кроки 0–4; крок 5 — лише текст)")
    ap.add_argument("--step", choices=("panic", "stress", "probe", "second_phone", "all"), help="який крок виконати")
    ap.add_argument("--ctl", default="COM7", help="UART1 (контракт), за замовч. COM7")
    ap.add_argument("--dbg", default="COM5", help="UART0 (консоль, 460800) і порт прошивки, за замовч. COM5")
    ap.add_argument("--iters", type=int, default=1000, help="крок panic: ітерацій m9b (за ТЗ 1000)")
    ap.add_argument("--to", choices=("sd", "usb", "both"), default="both", help="крок panic: куди перемикатись після BT (за замовч. both: SD і флешка)")
    ap.add_argument("--cycles", type=int, default=300, help="крок stress: циклів m5c5 (за ТЗ 300)")
    ap.add_argument("--seed", type=int, default=2, help="крок stress: --seed m5c5 (за ТЗ 2)")
    ap.add_argument("--second-cycles", type=int, default=100, help="крок second_phone: циклів (за ТЗ 100)")
    ap.add_argument("--second-seed", type=int, default=3, help="крок second_phone: --seed (за ТЗ 3)")
    ap.add_argument("--probe-secs", type=int, default=180, help="крок probe: тривалість одного збору, с (за ТЗ 180)")
    ap.add_argument("--probe-runs", type=int, default=2, help="крок probe: прогонів на кожну збірку (за ТЗ «двічі», кожен після скидання плати)")
    ap.add_argument("--logs-dir", default="logs", help="папка логів (за замовч. logs)")
    ap.add_argument("--pio", default="pio", help="команда PlatformIO (за замовч. pio)")
    ap.add_argument("--selftest", action="store_true", help="самотест розбору й PASS/FAIL на синтетичних даних (без портів)")
    a = ap.parse_args(argv)
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:  # noqa: BLE001
        pass
    if a.selftest:
        return selftest()
    if not a.step:
        ap.error("потрібен --step panic|stress|probe|second_phone|all (або --selftest)")
    if a.ctl.upper() == a.dbg.upper():
        ap.error("--ctl і --dbg мають бути різними портами (UART1 і UART0)")
    if a.iters < 1 or a.cycles < 1 or a.second_cycles < 1 or a.probe_runs < 1 or a.probe_secs < 1:
        ap.error("кількості мають бути ≥ 1")
    return Orch(a).run(a.step)


if __name__ == "__main__":
    sys.exit(main())
