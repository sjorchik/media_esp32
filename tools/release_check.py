#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""M9 (п. 4) / M12c: єдина команда перевірки релізу медіамодуля (fw 1.2.0, proto 6) по UART1 (працює на реліз-збірці, DBG не використовує).

Підключення: USB-UART адаптер (3,3 В) до UART1 модуля: адаптер TX -> GPIO32, адаптер RX <- GPIO33, GND; S3 ВІДʼЄДНАНИЙ;
телефон поблизу має мати вимкнений Bluetooth (потік BTPAIR/BTFORGET перевіряється без телефона). 921600 8N1.

  python tools/release_check.py COMx [--usb] [--fw 1.2.0] [--idle-secs 60] [--repeat 3] [--cycles 10]
  python tools/release_check.py --selftest        (самотест на імітованому модулі, без портів)

Етапи (кожна перевірка — рядок єдиної таблиці PASS/FAIL/SKIP/INFO у кінці):
  1 m5c4_frames  усі сценарії tools/m5c4_frames.py, КРІМ тих, що йдуть окремими етапами нижче (scope_autostart, bt_*, final);
                 без --usb: --usb-expected 0, з --usb: --usb-expected 1 --usb-flash (флешка з mp3 має стояти в гнізді);
                 src_sd_nomedia[_repeat] і scope_nav дають SKIP, якщо немає вийнятої картки / картки з ≥2 папками (як і раніше)
  2 m4c2_hotplug (лише з --usb, інтерактивно: скрипт просить вставити/вийняти флешку) insert/remove, src_latency, cmd_latency
  3 ready        HELLO,6 → перший кадр РІВНО READY,<fw>,6 (fw = 1.2.0), далі повний стан (з LISTID); HELLO,1..5 (чужі версії) → лише READY,<fw>,6 — етап 1, сценарій hello_wrong_ver
  4 get_full     GET при src=off: рівно STATE, MEDIA, BT, SCOPE, AUTOSTART, LISTID (0,0,0,0); з активним джерелом (usb з --usb, інакше sd, якщо картка є;
                 інакше SKIP): далі TRACK, FOLDER, META, TIME у цьому порядку (LISTID — перед TRACK)
  5 scope_echo   відлуння SCOPE/AUTOSTART лише при зміні, bad_arg, повний стан на GET/HELLO (сценарій scope_autostart із m5c4_frames;
                 тимчасово міняє SCOPE/AUTOSTART у NVS і відновлює їх)
  6 bt_flow      BTPAIR/BTFORGET без телефона (bt_pair_state, bt_forget, bt_pair із m5c4_frames; BTFORGET стирає збереженого телефона)
  7 no_reboot    --idle-secs (60) спокою: жодного READY, HB без пропусків seq і без пауз > 1,5 с
  8 final        увесь прогін: усі кадри валідні, HB без пропусків seq
  9 list         (M12c) tools/m11_list_check.py на тому самому порту (приймач етапів 1–8 уже зупинено): --src usb з --usb, інакше --src sd (якщо є картка;
                 без носія SKIP): список, дерево папок FLIST (depth), HELLO,5, PLAYFILE. PASS лише якщо «СПИСОК ПЕРЕВІРЕНО» (усі обовʼязкові рядки PASS)
Код виходу: 0 — немає FAIL; 1 — є FAIL; 2 — не вдалось відкрити порт / немає HB / не зайшла передумова.
"""
import argparse
import os
import sys
import threading
import time
from types import SimpleNamespace

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import m4c2_hotplug as H  # noqa: E402
import m5c4_frames as M  # noqa: E402
import m11_list_check as L  # noqa: E402  (етап 9: перевірка списку/дерева папок v6)

PASS, FAIL, SKIP, INFO = M.PASS, M.FAIL, M.SKIP, M.INFO
OWN_STAGES = {"scope_autostart", "bt_pair_state", "bt_forget", "bt_pair", "final"}  # у m5c4-етапі пропускаємо: йдуть окремо
FULL_ACTIVE = ["STATE", "MEDIA", "BT", "SCOPE", "AUTOSTART", "LISTID", "TRACK", "FOLDER", "META", "TIME"]


class Table:
    def __init__(self):
        self.rows = []
        self.list_src = None  # джерело для етапу 9 (usb | sd | None — немає носія); ставить run_checks

    def add(self, stage, name, status, detail):
        self.rows.append((stage, name, status, detail))
        print("[%s] %-9s %-22s %s" % (status, stage, name, detail), flush=True)

    def bad(self):
        return [r for r in self.rows if r[2] == FAIL]

    def render(self):
        w = max([len(r[1]) for r in self.rows] + [8])
        out = ["", "==== release_check: підсумок ====", "%-4s | %-9s | %-*s | %s" % ("", "етап", w, "перевірка", "результат")]
        out.append("-" * 78)
        for stage, name, st, det in self.rows:
            out.append("%-4s | %-9s | %-*s | %s" % (st, stage, w, name, det if len(det) <= 90 else det[:87] + "..."))
        n = {k: sum(1 for r in self.rows if r[2] == k) for k in (PASS, FAIL, SKIP, INFO)}
        out.append("-" * 78)
        out.append("PASS %d | FAIL %d | SKIP %d | INFO %d  →  %s" % (n[PASS], n[FAIL], n[SKIP], n[INFO], "РЕЛІЗ ПРОЙШОВ ПЕРЕВІРКУ" if not n[FAIL] else "ПРОВАЛ"))
        return out


def run_scn(tbl, stage, ctx, name, fn):
    try:
        st, det = fn(ctx)
    except Exception as e:  # noqa: BLE001
        st, det = FAIL, "виняток: %r" % e
    tbl.add(stage, name, st, det)
    return st


# ---------------------------------------------------------------- власні перевірки
def check_ready(ctx, fw):
    """HELLO,6 → перший не-HB кадр РІВНО READY,<fw>,6; далі STATE (повний стан, v5+: з LISTID)."""
    fr = M.cmd(ctx, "HELLO,%d" % M.PROTO_VER)
    if not fr:
        return FAIL, "HELLO,%d без відповіді" % M.PROTO_VER
    if not M.match(fr[0], "READY", [fw, str(M.PROTO_VER)]) or len(fr[0].args) != 2:
        return FAIL, "очікувалось READY,%s,%d першим кадром, отримано: %s" % (fw, M.PROTO_VER, M.fmt(fr[:3]))
    if len(fr) < 7 or [f.name for f in fr[1:7]] != FULL_ACTIVE[:6]:
        return FAIL, "після READY очікувався повний стан STATE, MEDIA, BT, SCOPE, AUTOSTART, LISTID: %s" % M.fmt(fr[1:8])
    return PASS, "READY,%s,%d + повний стан" % (fw, M.PROTO_VER)


def check_get_off(ctx):
    """GET при src=off: рівно шість кадрів у порядку STATE, MEDIA, BT, SCOPE, AUTOSTART, LISTID (без TRACK/FOLDER/META/TIME)."""
    M.send(ctx, "SRC,off")
    M.settle(ctx, 1.5)
    fr = M.cmd(ctx, "GET")
    names = [f.name for f in fr]
    if names != FULL_ACTIVE[:6]:
        return FAIL, "очікувалось %s, отримано %s" % (FULL_ACTIVE[:6], M.fmt(fr))
    if fr[0].args[:2] != ["off", "idle"]:
        return FAIL, "STATE має бути off,idle: " + fr[0].text()
    if fr[5].args != ["0", "0", "0", "0"]:
        return FAIL, "LISTID при src=off має бути 0,0,0,0: " + fr[5].text()
    return PASS, "src=off: " + M.fmt(fr)


def first_order(frames):
    """Імена кадрів у порядку ПЕРШОЇ появи кожного імені (асинхронний TIME/META не ламає порядок відповіді)."""
    seen = []
    for f in frames:
        if f.name not in seen:
            seen.append(f.name)
    return seen


def check_get_active(ctx, src, play_timeout=30.0):
    """SRC,<src> → STATE,<src>,play; GET → STATE, MEDIA, BT, SCOPE, AUTOSTART, LISTID, TRACK, FOLDER, META, TIME (порядок першої появи)."""
    mark = ctx.rx.count()
    M.send(ctx, "SRC,%s" % src)
    end = time.monotonic() + play_timeout
    ok = False
    while time.monotonic() < end and not ok:
        ok = any(f.name == "STATE" and f.args[:2] == [src, "play"] for f in ctx.rx.since(mark))
        time.sleep(0.1)
    try:
        if not ok:
            return FAIL, "STATE,%s,play не настав за %.0f с: %s" % (src, play_timeout, M.fmt(M.non_hb(ctx.rx.since(mark))[-6:]))
        time.sleep(1.2)  # дати TRACK/FOLDER/META/TIME звичайного потоку закінчитись
        fr = M.cmd(ctx, "GET", first_wait=1.5, quiet=0.4, max_wait=4.0)
        order = first_order(fr)
        if order != FULL_ACTIVE:
            return FAIL, "src=%s: порядок першої появи %s, очікувалось %s" % (src, order, FULL_ACTIVE)
        if fr[0].args[0] != src or fr[0].args[1] not in ("play", "pause"):
            return FAIL, "перший кадр має бути STATE,%s,play|pause: %s" % (src, fr[0].text())
        return PASS, "src=%s: %s" % (src, " → ".join(order))
    finally:
        M.send(ctx, "SRC,off")
        M.settle(ctx, 1.5)


def check_no_reboot(ctx, secs):
    """secs спокою: жодного READY, seq HB безперервний, пауз між HB > 1,5 с немає."""
    mark = ctx.rx.count()
    time.sleep(secs)
    fr = ctx.rx.since(mark)
    ready = [f for f in fr if f.name == "READY"]
    hb = [f for f in fr if f.name == "HB"]
    seq = [(a.args[0], b.args[0]) for a, b in zip(hb, hb[1:]) if (int(a.args[0]) + 1) % 65536 != int(b.args[0])]
    gap = max([b.t - a.t for a, b in zip(hb, hb[1:])] or [0.0])
    min_hb = int(secs * 0.9)
    bad = []
    if ready:
        bad.append("READY ×%d (перезавантаження)" % len(ready))
    if seq:
        bad.append("пропуски seq HB: %s" % seq[:3])
    if gap > 1.5:
        bad.append("пауза HB %.2f с > 1,5 с" % gap)
    if len(hb) < min_hb:
        bad.append("лише %d HB за %.0f с (очікувалось ≥ %d)" % (len(hb), secs, min_hb))
    if bad:
        return FAIL, "; ".join(bad)
    return PASS, "%.0f с: %d HB, макс. пауза %.2f с, READY немає" % (secs, len(hb), gap)


# ---------------------------------------------------------------- основний прогін
def run_checks(ctx, args, tbl, m5c4_only=None):
    """Повертає False, якщо передумова не виконана (далі безглуздо)."""
    # 1. m5c4_frames (без тих, що йдуть окремо)
    for name, fn in M.SCENARIOS:
        if name in OWN_STAGES or (m5c4_only and name not in m5c4_only):
            continue
        if name not in ("hb", "precond") and not ctx.base:
            tbl.add("m5c4", name, SKIP, "немає передумови")
            continue
        st = run_scn(tbl, "m5c4", ctx, name, fn)
        if name == "precond" and st == FAIL:
            print("Передумова не виконана — подальші етапи безглузді (S3 відключено? модуль у src=off?).")
            return False
    if not ctx.base:
        return False
    # 2. m4c2_hotplug (--usb)
    if args.usb:
        first = len(H.results)
        hargs = SimpleNamespace(repeat=args.repeat, cycles=args.cycles, unsupported=False, sd=False, bt=False, no_flash_latency=False)
        for fn in (H.step_insert_remove, H.step_src_latency, H.step_cmd_latency):
            try:
                fn(ctx, hargs)
            except Exception as e:  # noqa: BLE001
                H.rec(fn.__name__, FAIL, "виняток: %r" % e)
        for name, st, det in H.results[first:]:
            tbl.rows.append(("m4c2", name, st, det))  # H.rec уже надрукував рядок
    else:
        tbl.add("m4c2", "hotplug", SKIP, "без --usb")
    # 3. READY. Пауза: після m4c2 у каналі лишаються запізнілі відповіді на швидкі GET, вони гнали б відповідь на HELLO.
    M.send(ctx, "SRC,off")
    time.sleep(3.0)
    run_scn(tbl, "ready", ctx, "READY,%s,%d" % (args.fw, M.PROTO_VER), lambda c: check_ready(c, args.fw))
    # 4. повний стан
    run_scn(tbl, "get_full", ctx, "GET src=off", check_get_off)
    media = M.cmd(ctx, "GET")
    mm = [f for f in media if f.name == "MEDIA"]
    sd_on = bool(mm) and mm[0].args[0] == "1"
    usb_on = bool(mm) and len(mm[0].args) > 1 and mm[0].args[1] == "1"
    if args.usb:
        src = "usb" if usb_on else None
        why = "MEDIA usb=0: у гнізді немає флешки" if not usb_on else ""
        if src is None:
            tbl.add("get_full", "GET src=usb", FAIL, why)
    else:
        src = "sd" if sd_on else None
        if src is None:
            tbl.add("get_full", "GET src=sd", SKIP, "без --usb і без картки SD: активного джерела немає (вставте картку з mp3 й повторіть)")
    tbl.list_src = src  # етап 9 (m11_list_check) бере це джерело
    if src:
        run_scn(tbl, "get_full", ctx, "GET src=%s" % src, lambda c: check_get_active(c, src))
    # 5. SCOPE/AUTOSTART
    run_scn(tbl, "scope_echo", ctx, "SCOPE/AUTOSTART", M.sc_scope_autostart)
    # 6. BTPAIR/BTFORGET
    for name, fn in (("bt_pair_state", M.sc_bt_pair_state), ("bt_forget", M.sc_bt_forget), ("bt_pair", M.sc_bt_pair)):
        run_scn(tbl, "bt_flow", ctx, name, fn)
    # 7. без перезавантажень
    run_scn(tbl, "no_reboot", ctx, "%.0f с спокою" % args.idle_secs, lambda c: check_no_reboot(c, args.idle_secs))
    # 8. підсумок кадрів
    run_scn(tbl, "final", ctx, "усі кадри / HB", M.sc_final)
    return True


def run_list_stage(ser, args, tbl, k=1.0, list_timeout=60.0):
    """Етап 9 (M12c): m11_list_check на тому самому порту після зупинки приймача етапів 1–8 (два приймача на одному порту не можна).
    PASS лише якщо в m11_list_check усі обовʼязкові рядки PASS (код 0); код 1/2 → FAIL. Без носія (tbl.list_src = None) → SKIP."""
    src = tbl.list_src
    if src is None:
        tbl.add("list", "m11_list_check", SKIP, "немає носія: вставте картку SD з mp3 або запустіть з --usb")
        return
    name = "m11_list_check --src %s" % src
    out = L.Out(L.new_log_path())
    try:
        la = SimpleNamespace(src=src, samples=12, seed=1, no_play=False, fw=args.fw, list_timeout=list_timeout)
        code, lt = L.run(la, ser, out, k)
    except Exception as e:  # noqa: BLE001
        tbl.add("list", name, FAIL, "виняток: %r" % e)
        return
    finally:
        out.close()
    n_pass = sum(1 for r in lt.rows if r["status"] == PASS)
    if code == 0:
        tbl.add("list", name, PASS, "СПИСОК ПЕРЕВІРЕНО: PASS %d, обовʼязкових не PASS 0; лог %s" % (n_pass, os.path.basename(out.path)))
    else:
        names = [r["name"] for r in lt.bad()][:2]
        tbl.add("list", name, FAIL, "код %d; обовʼязкові не PASS: %d%s; лог %s" % (
            code, len(lt.bad()), (" (" + "; ".join(names) + ")") if names else "", os.path.basename(out.path)))


def main(argv=None):
    ap = argparse.ArgumentParser(description="M9: єдина перевірка релізу медіамодуля по UART1 (без DBG)")
    ap.add_argument("port", nargs="?", help="COM-порт USB-UART адаптера на UART1 модуля, напр. COM7")
    ap.add_argument("--baud", type=int, default=921600)
    ap.add_argument("--usb", action="store_true", help="збірка з USB і флешка з mp3 у гнізді: m4c2_hotplug (інтерактивно), --usb-expected 1 --usb-flash")
    ap.add_argument("--fw", default=M.FW_VERSION, help="очікувана версія прошивки в READY (за замовч. %s)" % M.FW_VERSION)
    ap.add_argument("--idle-secs", type=float, default=60.0, help="тривалість перевірки «без перезавантажень», с (за замовч. 60)")
    ap.add_argument("--repeat", type=int, default=3, help="m4c2: скільки разів вставити/вийняти флешку")
    ap.add_argument("--cycles", type=int, default=10, help="m4c2: циклів SRC,usb/SRC,sd")
    ap.add_argument("--expect-title", help="очікувана назва треку для сценарію meta_escape (як у m5c4_frames)")
    ap.add_argument("--selftest", action="store_true", help="самотест на імітованому модулі (без портів)")
    args = ap.parse_args(argv)
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:  # noqa: BLE001
        pass
    if args.selftest:
        return selftest()
    if not args.port:
        ap.error("потрібен COM-порт (напр. COM7)")
    if M.serial is None:
        print("Потрібен pyserial:  pip install pyserial")
        return 2
    try:
        ser = M.serial.Serial(args.port, args.baud, timeout=0.05, write_timeout=2)
    except Exception as e:  # noqa: BLE001
        print("Не вдалось відкрити %s: %s" % (args.port, e))
        return 2
    rx = M.Rx(ser)
    rx.start()
    margs = SimpleNamespace(usb_expected=1 if args.usb else 0, usb_flash=bool(args.usb), expect_title=args.expect_title, max_next=5, fw=args.fw)
    ctx = M.Ctx(ser, rx, margs)
    tbl = Table()
    t0 = time.monotonic()
    ok = False
    try:
        ok = run_checks(ctx, args, tbl)
    finally:
        try:
            M.send(ctx, "SRC,off")
            time.sleep(0.3)
        except Exception:  # noqa: BLE001
            pass
        rx.stop_flag = True
        rx.join(1.0)
        if not ok:
            ser.close()
    if ok:  # етап 9 на тому самому порту (приймач етапів 1–8 уже зупинено)
        try:
            run_list_stage(ser, args, tbl)
        finally:
            ser.close()
    for s in tbl.render():
        print(s)
    print("Тривалість %.0f с; кадрів від модуля: %d, биті: %d" % (time.monotonic() - t0, rx.count(), rx.bad))
    if not ok:
        return 2
    return 1 if tbl.bad() else 0


# ---------------------------------------------------------------- імітований модуль для --selftest
class FakeSerial:
    """Мінімальний замінник pyserial: read(n) із таймаутом, write/flush/close, in_waiting."""

    def __init__(self):
        self._rx = bytearray()  # байти, що модуль «надіслав» скрипту
        self._tx = bytearray()  # байти, що скрипт надіслав модулю
        self._lock = threading.Lock()
        self.closed = False

    def read(self, n=1):
        end = time.monotonic() + 0.05
        while time.monotonic() < end:
            with self._lock:
                if self._rx:
                    out = bytes(self._rx[:n])
                    del self._rx[:n]
                    return out
            time.sleep(0.002)
        return b""

    @property
    def in_waiting(self):
        with self._lock:
            return len(self._rx)

    def write(self, data):
        with self._lock:
            self._tx += data

    def flush(self):
        pass

    def close(self):
        self.closed = True

    # бік модуля
    def dev_put(self, data):
        with self._lock:
            self._rx += data

    def dev_take(self):
        with self._lock:
            out = bytes(self._tx)
            self._tx.clear()
        return out


class FakeModule(threading.Thread):
    """Імітує поведінку модуля за контрактом (лише те, що потрібне вибраним сценаріям). fw/reboot_at — для негативних тестів."""

    def __init__(self, ser, fw=M.FW_VERSION, sd=0, usb=0, usb_state_order=None, reboot_after=None, drop_hb_after=None):
        super().__init__(daemon=True)
        self.ser, self.fw, self.sd, self.usb = ser, fw, sd, usb
        self.order = usb_state_order  # None — правильний порядок GET; список — підміна порядку (негативний тест)
        self.reboot_after, self.drop_hb_after = reboot_after, drop_hb_after
        self.src, self.state, self.shuf, self.rep, self.scope, self.auto = "off", "idle", "0", "0", "0", "1"
        self.pairing = False
        self.lid = "0"  # v5: id чинного списку (0 — списку немає)
        self.nomedia_sent = {"sd": False, "usb": False}
        self.seq = 0
        self.stop_flag = False
        self.t0 = time.monotonic()
        self.buf = b""
        self.pending = []  # (час, [кадри])

    def emit(self, name, *args):
        self.ser.dev_put(M.make_frame(",".join([name] + list(args))))

    def full_state(self):
        fs = [("STATE", [self.src, self.state, self.shuf, self.rep]), ("MEDIA", [str(self.sd), str(self.usb)]), ("BT", ["disconnected", ""]),
              ("SCOPE", [self.scope]), ("AUTOSTART", [self.auto]),
              ("LISTID", [self.lid, "3" if self.lid != "0" else "0", "1" if self.lid != "0" else "0", "0"])]  # v5: LISTID у повному стані
        if self.src in ("sd", "usb") and self.state in ("play", "pause"):
            fs += [("TRACK", ["1", "3"]), ("FOLDER", ["Music", "3"]), ("META", ["Artist", "Title", "Album"]), ("TIME", ["5", "200"])]
        if self.order:
            fs = sorted(fs, key=lambda x: self.order.index(x[0]) if x[0] in self.order else 99)
        return fs

    def handle(self, body):
        parts = body.split(",")
        name, a = parts[0], parts[1:]
        if name == "HELLO":
            try:
                v = int(a[0])
            except (ValueError, IndexError):
                self.emit("ERR", "bad_arg", "HELLO")
                return
            self.emit("READY", self.fw, str(M.PROTO_VER))
            if v == M.PROTO_VER:
                for n, ar in self.full_state():
                    self.emit(n, *ar)
        elif name == "GET":
            for n, ar in self.full_state():
                self.emit(n, *ar)
        elif name == "SRC":
            self.set_src(a[0] if a else "")
        elif name in ("SCOPE", "AUTOSTART"):
            if len(a) != 1 or a[0] not in ("0", "1"):
                self.emit("ERR", "bad_arg", name)
                return
            cur = self.scope if name == "SCOPE" else self.auto
            if a[0] != cur:
                if name == "SCOPE":
                    self.scope = a[0]
                else:
                    self.auto = a[0]
                self.emit(name, a[0])
        elif name == "BTPAIR":
            if self.src != "bt":
                self.emit("ERR", "bad_state", "BTPAIR")
            elif not self.pairing:
                self.pairing = True
                self.emit("BT", "pairing", "")
        elif name == "BTFORGET":
            self.emit("BT", "disconnected", "")
        elif name in ("SHUF", "REP", "LVL"):
            pass

    def set_src(self, want):
        if want == self.src:
            return
        if want in ("sd", "usb"):
            present = self.sd if want == "sd" else self.usb
            self.src = want
            if not present:
                self.state = "idle"
                self.emit("STATE", want, "idle", self.shuf, self.rep)
                self.emit("ERR", "no_media")
                return
            self.state = "scan"
            self.emit("STATE", want, "scan", self.shuf, self.rep)
            self.pending.append((time.monotonic() + 0.5, ["play"]))
        elif want == "bt":
            self.src, self.state = "bt", "idle"
            self.emit("STATE", "bt", "idle", self.shuf, self.rep)
        elif want == "off":
            if self.pairing:
                self.pairing = False
                self.emit("BT", "disconnected", "")
            if self.lid != "0":
                self.lid = "0"
                self.emit("LISTID", "0", "0", "0", "0")
            self.src, self.state = "off", "idle"
            self.emit("STATE", "off", "idle", self.shuf, self.rep)

    def run(self):
        last_hb = last_time = time.monotonic()
        rebooted = False
        while not self.stop_flag:
            now = time.monotonic()
            data = self.ser.dev_take()
            if data:
                self.buf += data
                while b"\n" in self.buf:
                    line, self.buf = self.buf.split(b"\n", 1)
                    line = line.strip(b"\r")
                    if line.startswith(b"$") and b"*" in line:
                        body, _, cs = line[1:].rpartition(b"*")
                        if cs == b"%02X" % M.xor_sum(body):
                            self.handle(body.decode("utf-8"))
            for item in list(self.pending):
                if now >= item[0]:
                    self.pending.remove(item)
                    if self.src in ("sd", "usb") and self.state == "scan":
                        self.state = "play"
                        self.lid = "1"
                        for n, ar in self.full_state()[5:]:
                            self.emit(n, *ar)
                        self.emit("STATE", self.src, "play", self.shuf, self.rep)
            if now - last_hb >= 1.0:
                last_hb = now
                if not (self.drop_hb_after and now - self.t0 > self.drop_hb_after):
                    self.emit("HB", str(self.seq))
                self.seq = (self.seq + 1) % 65536
                if self.src in ("sd", "usb") and self.state == "play":
                    self.emit("TIME", str(int(now - self.t0)), "200")
            if self.reboot_after and not rebooted and now - self.t0 > self.reboot_after:
                rebooted = True
                self.emit("READY", self.fw, str(M.PROTO_VER))
            time.sleep(0.005)


def selftest():
    """Проганяє release_check на імітованому модулі: позитивний прогін (sd і usb) і негативні випадки (чужа fw, порядок GET, READY посеред спокою)."""
    bad = 0

    def chk(title, ok, extra=""):
        nonlocal bad
        bad += not ok
        print("[%s] %s %s" % ("ok" if ok else "НЕВІРНО", title, extra))

    def prep(usb, **kw):
        ser = FakeSerial()
        dev = FakeModule(ser, usb=usb, **kw)
        dev.start()
        rx = M.Rx(ser)
        rx.start()
        margs = SimpleNamespace(usb_expected=usb, usb_flash=False, expect_title=None, max_next=5, fw=M.FW_VERSION)
        return ser, dev, rx, M.Ctx(ser, rx, margs)

    def close(dev, rx):
        dev.stop_flag = True
        rx.stop_flag = True
        rx.join(1.0)
        dev.join(1.0)

    H.ask = lambda text: ""  # без інтерактиву
    sub = {"precond", "hello", "hello_wrong_ver", "get", "media_usb", "src_off_idem"}
    # 1) позитивний прогін з імітованою флешкою (повний стан із TRACK/FOLDER/META/TIME) і коротким спокоєм
    args = SimpleNamespace(usb=False, fw=M.FW_VERSION, idle_secs=3.0, repeat=1, cycles=1)
    ser, dev, rx, ctx = prep(1)
    tbl = Table()
    ctx.args.usb_expected = 1
    try:
        # прогін без --usb, але з sd=0: активного джерела немає → SKIP; usb перевіряємо окремо
        ok = run_checks(ctx, args, tbl, m5c4_only=sub)
        chk("повний прогін (без --usb, sd=0): без FAIL", ok and not tbl.bad(), "FAIL=%s" % [(r[1], r[3]) for r in tbl.bad()])
        names = [(r[0], r[1]) for r in tbl.rows]
        for want in (("ready", "READY,%s,%d" % (M.FW_VERSION, M.PROTO_VER)), ("get_full", "GET src=off"), ("scope_echo", "SCOPE/AUTOSTART"), ("bt_flow", "bt_pair_state"),
                     ("bt_flow", "bt_forget"), ("bt_flow", "bt_pair"), ("no_reboot", "3 с спокою"), ("final", "усі кадри / HB")):
            chk("є рядок %s/%s" % want, want in names)
        chk("get_full/GET src=sd = SKIP (картки немає)", any(r[0] == "get_full" and r[1] == "GET src=sd" and r[2] == SKIP for r in tbl.rows))
        # active usb окремо
        st, det = check_get_active(ctx, "usb", play_timeout=5.0)
        chk("GET при активному usb: порядок STATE,MEDIA,BT,SCOPE,AUTOSTART,TRACK,FOLDER,META,TIME", st == PASS, det)
        for s in tbl.render():
            print("   | " + s)
    finally:
        close(dev, rx)
    # 2) негативні випадки
    ser, dev, rx, ctx = prep(0, fw="0.3.0")
    try:
        M.send(ctx, "SRC,off")
        time.sleep(0.5)
        st, det = check_ready(ctx, M.FW_VERSION)
        chk("стара fw=0.3.0 → READY-перевірка FAIL", st == FAIL, det)
        st, det = M.sc_hello(Ctx_with_base(ctx))
        chk("m5c4 sc_hello з fw=0.3.0 → FAIL", st == FAIL, det)
    finally:
        close(dev, rx)
    ser, dev, rx, ctx = prep(1, usb_state_order=["STATE", "MEDIA", "SCOPE", "BT", "AUTOSTART", "LISTID", "TRACK", "FOLDER", "META", "TIME"])
    try:
        st, det = check_get_active(ctx, "usb", play_timeout=5.0)
        chk("порядок SCOPE перед BT → get_full FAIL", st == FAIL, det)
    finally:
        close(dev, rx)
    ser, dev, rx, ctx = prep(0, reboot_after=2.0)
    try:
        st, det = check_no_reboot(ctx, 4.0)
        chk("READY посеред спокою → no_reboot FAIL", st == FAIL and "READY" in det, det)
    finally:
        close(dev, rx)
    ser, dev, rx, ctx = prep(0, drop_hb_after=2.0)
    try:
        st, det = check_no_reboot(ctx, 5.0)
        chk("зникнення HB → no_reboot FAIL", st == FAIL, det)
    finally:
        close(dev, rx)
    ser, dev, rx, ctx = prep(0)
    try:
        st, det = check_no_reboot(ctx, 3.0)
        chk("спокій без подій → no_reboot PASS", st == PASS, det)
    finally:
        close(dev, rx)
    # 3) етап 9 (M12c): m11_list_check на тому самому порту; імітований модуль v6 із m11_list_check (дерево папок)
    tb = Table()
    run_list_stage(None, SimpleNamespace(fw=M.FW_VERSION), tb)
    chk("етап 9 без носія (list_src=None) → SKIP", tb.rows[-1][0] == "list" and tb.rows[-1][2] == SKIP, tb.rows[-1][3])
    for fault, want, title in ((None, PASS, "дерево v6 без збоїв → PASS"), ("depth_jump", FAIL, "depth стрибає на 3 → FAIL"),
                               ("sum", FAIL, "Σ кількостей ≠ треків → FAIL")):
        ser = L.FakeSerial()
        dev = L.FakeModule(ser, fault=fault)
        dev.start()
        tb = Table()
        tb.list_src = "sd"
        try:
            run_list_stage(ser, SimpleNamespace(fw=M.FW_VERSION), tb, k=0.25, list_timeout=20.0)
        finally:
            dev.stop_flag = True
            dev.join(1.0)
        r = tb.rows[-1]
        chk("етап 9: %s" % title, r[0] == "list" and r[2] == want, "%s: %s" % (r[2], r[3]))
    print("САМОТЕСТ: %s" % ("УСПІХ" if not bad else "ПРОВАЛ (%d)" % bad))
    return 1 if bad else 0


def Ctx_with_base(ctx):
    """Для виклику сценаріїв m5c4, що читають ctx.base (sc_hello): виконує precond і повертає той самий ctx."""
    M.sc_precond(ctx)
    return ctx


if __name__ == "__main__":
    sys.exit(main())
