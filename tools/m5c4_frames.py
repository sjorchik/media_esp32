#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""M5c4/M5c4b/M6b/M6c/M7a/M7b/M11c2b/M12c: перевірка протоколу UART1 медіамодуля WROOM (контракт proto_ver=6) на залізі.

Підключення: USB-UART адаптер (3,3 В) до UART1 модуля:
  адаптер TX -> GPIO32 (RX модуля), адаптер RX <- GPIO33 (TX модуля), спільна земля.
S3 має бути ВІДКЛЮЧЕНИЙ від GPIO32/33 (див. hwcheck_M5c4.md). Швидкість 921600 8N1.

Запуск:  python tools/m5c4_frames.py COMx
Скрипт шле кадри з правильною XOR-сумою й друкує PASS / FAIL / SKIP / INFO по кожному сценарію.
Код виходу 0 — немає FAIL; 1 — є FAIL; 2 — не вдалось відкрити порт / не зайшла передумова.
Сценарії eq_lvl / eq_lvl_bad (M6b, M6c) працюють лише з LVL і лишають LVL 0 дБ; кадри EQ (видалено у v3) дають ERR,unknown_cmd,EQ.
Застосовані значення LVL видно лише в UART0 (DBG,lvl).
M12c (v6): READY,1.2.0,6; HELLO,1/2/3/4/5 — чужі версії (лише READY), HELLO,6 — READY + повний стан із LISTID (при src=off LISTID,0,0,0,0).
Сценарій not_implemented перевіряє v5/v6 (арність і стани LIST/FLIST/PLAYFILE без змін у v6): LIST/FLIST/PLAYFILE більше не not_implemented (src=off → bad_state, синтаксис → bad_arg); невідома команда → unknown_cmd.
M9: READY має нести fw=1.2.0 (FW_VERSION нижче, прапор --fw), інакше sc_hello і sc_hello_wrong_ver дають FAIL.
M7a (v4): HELLO,1/2/3 — чужі версії (лише READY,<fw>,<proto>). Сценарії bt_pair_state, bt_forget, bt_pair перевіряють BTPAIR/BTFORGET
і події BT,pairing, / BT,disconnected, БЕЗ телефона (телефон поблизу, що вже підключений або парується, їх зіпсує: вимкніть BT на телефоні).
Вони стирають збережений телефон модуля (BTFORGET) і лишають модуль у SRC,off.
M7b (v4, частина 2): сценарій scope_autostart (без носія) перевіряє SCOPE/AUTOSTART — bad_arg, відлуння лише при зміні, повний
стан на GET/HELLO (STATE, MEDIA, BT, SCOPE, AUTOSTART); він змінює збережені SCOPE/AUTOSTART у NVS і наприкінці відновлює їх.
Сценарій scope_nav (потрібна картка SD щонайменше з 2 папками з треками, інакше SKIP) перевіряє SCOPE=1: TRACK у папці, NEXT/PREV
по колу, FNEXT/FPREV, shuffle лише по папці; наприкінці відновлює SHUF/REP/SCOPE і SRC,off. Автостарт після ребуту скриптом не
перевіряється (потрібне скидання плати) — див. hwcheck_M7b.md.
Ручні сценарії (src_sd_nomedia, src_sd_nomedia_repeat) потребують вийнятої картки SD, інакше SKIP.
Звичайні сценарії (крім SKIP) залишають модуль у SRC,off із початковими shuf/rep.
"""
import argparse
import sys
import threading
import time

try:
    import serial  # pyserial
except ImportError:  # пояснення замість traceback
    serial = None

MAX_FRAME = 255
FW_VERSION = "1.2.0"  # M12b: 1.1.1 → 1.2.0; M11f: 1.1.0 → 1.1.1; M11c2b: 1.0.0 → 1.1.0; M9: очікувана версія прошивки в READY,<fw>,<proto> (перевизначається --fw)
PROTO_VER = 6  # M12b: v5 → v6 (запис FLIST = 4 поля із depth); M11c2b: v4 → v5 (LIST, FLIST, PLAYFILE, LISTID у повному стані); M7b: SCOPE, AUTOSTART (ще v4); M7a: v3 → v4 (BTPAIR, BTFORGET, BT,pairing,); M6c: v2 → v3 (видалено EQ); M6b: v1 → v2 (додано EQ, LVL)


# ---------------------------------------------------------------- кадри
def xor_sum(b):
    x = 0
    for c in b:
        x ^= c
    return x


def make_frame(body):
    if isinstance(body, str):
        body = body.encode("utf-8")
    return b"$" + body + b"*%02X\n" % xor_sum(body)


def pct_decode(b):
    out = bytearray()
    i = 0
    while i < len(b):
        if b[i] == 0x25 and i + 2 < len(b):
            try:
                out.append(int(b[i + 1:i + 3], 16))
                i += 3
                continue
            except ValueError:
                pass
        out.append(b[i])
        i += 1
    return out.decode("utf-8", errors="replace")


class Frame:
    def __init__(self, t, body, raw):
        self.t = t
        self.raw = raw
        parts = body.split(b",")
        self.name = parts[0].decode("ascii", errors="replace")
        self.args = [pct_decode(p) for p in parts[1:]]

    def text(self):
        return ",".join([self.name] + self.args)

    def __repr__(self):
        return self.text()


class Rx(threading.Thread):
    """Читає UART, розбирає кадри модуля за контрактом, рахує биті/завеликі."""

    def __init__(self, ser):
        super().__init__(daemon=True)
        self.ser = ser
        self.lock = threading.Lock()
        self.frames = []
        self.bad = 0
        self.max_len = 0
        self.stop_flag = False
        self.buf = None
        self.n = 0

    def run(self):
        while not self.stop_flag:
            try:
                data = self.ser.read(256)
            except Exception:
                break
            now = time.monotonic()
            for b in data:
                self._feed(b, now)

    def _feed(self, b, now):
        if b == 0x24:  # '$' — початок / ресинхронізація
            self.buf = bytearray()
            self.n = 1
            return
        if self.buf is None:
            return
        self.n += 1
        if b == 0x0D:
            return
        if b == 0x0A:
            self._finish(now)
            self.buf = None
            return
        self.buf.append(b)

    def _finish(self, now):
        total = self.n  # '$' + тіло + CR (якщо були) + LF; LF уже пораховано в _feed
        buf = bytes(self.buf)
        self.max_len = max(self.max_len, total)
        ok = total <= MAX_FRAME and len(buf) >= 4 and buf[-3] == 0x2A
        if ok:
            try:
                got = int(buf[-2:].decode("ascii"), 16)
                ok = buf[-2:] == buf[-2:].upper() and xor_sum(buf[:-3]) == got
            except ValueError:
                ok = False
        if not ok:
            self.bad += 1
            return
        fr = Frame(now, buf[:-3], buf)
        with self.lock:
            self.frames.append(fr)

    def count(self):
        with self.lock:
            return len(self.frames)

    def since(self, mark):
        with self.lock:
            return list(self.frames[mark:])


# ---------------------------------------------------------------- контекст і хелпери
class Ctx:
    def __init__(self, ser, rx, args):
        self.ser = ser
        self.rx = rx
        self.args = args
        self.base = {}  # початкові shuf/rep, media, bt


def send(ctx, body):
    ctx.ser.write(make_frame(body))
    ctx.ser.flush()


def send_raw(ctx, data):
    ctx.ser.write(data)
    ctx.ser.flush()


def non_hb(frames):
    return [f for f in frames if f.name != "HB"]


def collect(ctx, mark, first_wait=1.2, quiet=0.3, max_wait=4.0):
    """Чекає перші не-HB кадри (до first_wait), далі — тишу quiet. Повертає не-HB кадри після mark."""
    t0 = time.monotonic()
    last = None
    while True:
        now = time.monotonic()
        fr = non_hb(ctx.rx.since(mark))
        if fr:
            n = len(fr)
            if last is None or n != last[0]:
                last = (n, now)
            elif now - last[1] >= quiet:
                return fr
        elif now - t0 >= first_wait:
            return []
        if now - t0 >= max_wait:
            return fr
        time.sleep(0.02)


def silence(ctx, mark, dur=0.7):
    time.sleep(dur)
    return non_hb(ctx.rx.since(mark))


def fmt(frames):
    return "[" + " | ".join(f.text() for f in frames) + "]" if frames else "[нічого]"


def match(frame, name, args):
    if frame.name != name:
        return False
    for i, a in enumerate(args):
        if a is None:
            continue
        if i >= len(frame.args) or frame.args[i] != a:
            return False
    return len(frame.args) >= len(args)


def expect(frames, specs):
    """specs: [(NAME, [арг або None, ...]), ...] — рівно такі кадри в такому порядку."""
    if len(frames) != len(specs):
        return False, "очікувалось %d кадр(ів), отримано %d: %s" % (len(specs), len(frames), fmt(frames))
    for f, (n, a) in zip(frames, specs):
        if not match(f, n, a):
            return False, "очікувалось %s%s, отримано %s" % (n, ("," + ",".join("*" if x is None else x for x in a)) if a else "", f.text())
    return True, fmt(frames)


def cmd(ctx, body, **kw):
    mark = ctx.rx.count()
    send(ctx, body)
    return collect(ctx, mark, **kw)


def settle(ctx, t=0.6):
    time.sleep(t)


# ---------------------------------------------------------------- сценарії (повертають (статус, деталь))
PASS, FAIL, SKIP, INFO = "PASS", "FAIL", "SKIP", "INFO"


def sc_hb(ctx):
    """HB від модуля: інтервал 1000 мс, seq по колу."""
    mark = ctx.rx.count()
    time.sleep(6.6)
    hb = [f for f in ctx.rx.since(mark) if f.name == "HB"]
    if len(hb) < 5:
        return FAIL, "отримано лише %d HB за 6,6 с (немає звʼязку? перевір проводку й швидкість)" % len(hb)
    iv = [b.t - a.t for a, b in zip(hb, hb[1:])]
    mean = sum(iv) / len(iv)
    bad_iv = [round(x, 3) for x in iv if not 0.7 <= x <= 1.3]
    seqs = [int(f.args[0]) for f in hb]
    bad_seq = [(a, b) for a, b in zip(seqs, seqs[1:]) if (a + 1) % 65536 != b]
    if bad_iv or not 0.95 <= mean <= 1.05:
        return FAIL, "інтервали: середній %.3f с, поза 0,7–1,3 с: %s" % (mean, bad_iv)
    if bad_seq:
        return FAIL, "seq не послідовний: %s" % bad_seq
    return PASS, "%d HB, середній інтервал %.3f с, seq %d..%d" % (len(hb), mean, seqs[0], seqs[-1])


def sc_precond(ctx):
    """Передумова: SRC,off, потім GET; запамʼятовує shuf/rep і media."""
    send(ctx, "SRC,off")
    settle(ctx, 1.5)
    fr = cmd(ctx, "GET")
    ok, d = expect(fr, [("STATE", ["off", "idle", None, None]), ("MEDIA", [None, None]), ("BT", [None, None]),
                        ("SCOPE", [None]), ("AUTOSTART", [None]), ("LISTID", ["0", "0", "0", "0"])])  # M7b: SCOPE і AUTOSTART; v5: LISTID у повному стані
    if not ok:
        return FAIL, "після SRC,off GET: " + d
    st = fr[0].args
    ctx.base = {"shuf": st[2], "rep": st[3], "sd": fr[1].args[0], "usb": fr[1].args[1], "bt": fr[2].args[0],
                "scope": fr[3].args[0], "autostart": fr[4].args[0]}
    if ctx.base["scope"] not in ("0", "1") or ctx.base["autostart"] not in ("0", "1"):
        return FAIL, "SCOPE/AUTOSTART мають бути 0/1: " + fmt(fr)
    return PASS, "старт src=off idle, shuf=%s rep=%s, media sd=%s usb=%s, bt=%s, scope=%s, autostart=%s" % (
        st[2], st[3], ctx.base["sd"], ctx.base["usb"], ctx.base["bt"], ctx.base["scope"], ctx.base["autostart"])


def sc_bad_checksum(ctx):
    good = make_frame("PLAY")
    bad = good[:-3] + b"%02X\n" % ((xor_sum(b"PLAY") + 1) & 0xFF)
    mark = ctx.rx.count()
    send_raw(ctx, bad)
    fr = silence(ctx, mark)
    if fr:
        return FAIL, "кадр із поганою сумою не мовчки відкинуто: " + fmt(fr)
    for name, raw in (("без суми", b"$PLAY\n"), ("порожня сума", b"$PLAY*\n"), ("одна цифра", b"$PLAY*0\n"),
                      ("не hex", b"$PLAY*ZZ\n")):
        mark = ctx.rx.count()
        send_raw(ctx, raw)
        fr = silence(ctx, mark, 0.4)
        if fr:
            return FAIL, "%s: не мовчки: %s" % (name, fmt(fr))
    fr = cmd(ctx, "PLAY")  # контроль: валідний PLAY при src=off → bad_state
    ok, d = expect(fr, [("ERR", ["bad_state", "PLAY"])])
    return (PASS, "поганий кадр — тиша, контроль відповів " + d) if ok else (FAIL, "контроль: " + d)


def sc_oversize(ctx):
    for n in (251, 400):
        mark = ctx.rx.count()
        send_raw(ctx, make_frame("X" * n))
        fr = silence(ctx, mark)
        if fr:
            return FAIL, "кадр із тілом %d Б (завеликий) не відкинуто: %s" % (n, fmt(fr))
    mark = ctx.rx.count()
    send_raw(ctx, make_frame("X" * 250))  # рівно 255 Б з '$' і LF — межа, має прийматись
    fr = collect(ctx, mark)
    if len(fr) != 1 or not match(fr[0], "ERR", ["unknown_cmd"]):
        return FAIL, "кадр 255 Б (межа) має прийматись → ERR,unknown_cmd: " + fmt(fr)
    det = fr[0].args[1] if len(fr[0].args) > 1 else ""
    if len(det) < 200 or det.strip("X"):
        return FAIL, "деталь ERR порожня/спотворена (довжина %d)" % len(det)
    return PASS, "251 і 400 Б — тиша; 250 Б тіла (255 Б кадр) прийнято, ERR із деталлю %d Б" % len(det)


def sc_no_dollar(ctx):
    for raw in (b"PLAY*04\n", b"GET\n", b"HELLO,1\n"):
        mark = ctx.rx.count()
        send_raw(ctx, raw)
        fr = silence(ctx, mark, 0.4)
        if fr:
            return FAIL, "%r без '$' не мовчки: %s" % (raw, fmt(fr))
    return PASS, "кадри без '$' — тиша"


def sc_resync(ctx):
    cases = [(b"junk\n$SRC,s$PLAY*04\r\n", "сміття + обірваний кадр + валідний (CRLF)"),
             (b"$$$PLAY*04\n", "кілька '$' підряд"),
             (b"$HB,$PLAY*04\n", "'$' усередині тіла")]
    for raw, what in cases:
        mark = ctx.rx.count()
        send_raw(ctx, raw)
        fr = collect(ctx, mark)
        ok, d = expect(fr, [("ERR", ["bad_state", "PLAY"])])
        if not ok:
            return FAIL, "%s: %s" % (what, d)
    return PASS, "ресинхронізація по '$' працює (3 варіанти), CR ігнорується"


def sc_unknown_cmd(ctx):
    for body, nm in (("FOO", "FOO"), ("play", "play"), ("FOO,1,2", "FOO"), ("DBG,heap", "DBG")):
        ok, d = expect(cmd(ctx, body), [("ERR", ["unknown_cmd", nm])])
        if not ok:
            return FAIL, "%s: %s" % (body, d)
    return PASS, "невідома команда → ERR,unknown_cmd,<NAME> (4 випадки, зокрема регістр і DBG з UART1)"


def sc_bad_arg(ctx):
    cases = [("SRC,xyz", "SRC"), ("SRC", "SRC"), ("SRC,sd,x", "SRC"), ("SHUF,2", "SHUF"), ("SHUF", "SHUF"),
             ("SHUF,-1", "SHUF"), ("SHUF,+1", "SHUF"), ("SHUF, 1", "SHUF"), ("SHUF,abc", "SHUF"), ("REP,3", "REP"),
             ("REP", "REP"), ("REP,x", "REP"), ("PLAY,1", "PLAY"), ("GET,1", "GET"), ("NEXT,1", "NEXT"), ("HELLO", "HELLO"),
             ("BTPAIR,1", "BTPAIR"), ("BTPAIR,", "BTPAIR"), ("BTFORGET,x", "BTFORGET"), ("BTFORGET,1,2", "BTFORGET"),  # M7a
             ("SCOPE", "SCOPE"), ("SCOPE,2", "SCOPE"), ("SCOPE,x", "SCOPE"), ("SCOPE,", "SCOPE"), ("SCOPE,-1", "SCOPE"),
             ("SCOPE,1,0", "SCOPE"), ("AUTOSTART", "AUTOSTART"), ("AUTOSTART,2", "AUTOSTART"), ("AUTOSTART,x", "AUTOSTART"),
             ("AUTOSTART,", "AUTOSTART"), ("AUTOSTART,-1", "AUTOSTART"), ("AUTOSTART,1,1", "AUTOSTART")]  # M7b
    for body, nm in cases:
        ok, d = expect(cmd(ctx, body), [("ERR", ["bad_arg", nm])])
        if not ok:
            return FAIL, "%s: %s" % (body, d)
    fr = cmd(ctx, "GET")
    if not fr or fr[0].name != "STATE" or fr[0].args[2:4] != [ctx.base["shuf"], ctx.base["rep"]]:
        return FAIL, "після bad_arg змінився shuf/rep: " + fmt(fr)
    sc = [f for f in fr if f.name == "SCOPE"]
    au = [f for f in fr if f.name == "AUTOSTART"]
    if not sc or not au or sc[0].args != [ctx.base["scope"]] or au[0].args != [ctx.base["autostart"]]:
        return FAIL, "після bad_arg змінився scope/autostart: " + fmt(fr)  # M7b: нічого не застосовується
    return PASS, "%d випадків bad_arg, стан не змінився" % len(cases)


def sc_not_implemented(ctx):
    """v5 (M11c2b): LIST/FLIST/PLAYFILE реалізовано, not_implemented їх більше не стосується. Без носія (src=off): синтаксис → bad_arg,
    коректні запити → bad_state (стан раніше за id: PLAYFILE,3,1 теж bad_state); невідома команда → unknown_cmd."""
    for body, nm in (("LIST,0,10", "LIST"), ("LIST", "LIST"), ("LIST,1", "LIST"), ("LIST,1,33", "LIST"), ("FLIST,0,1", "FLIST"),
                     ("PLAYFILE", "PLAYFILE"), ("PLAYFILE,0", "PLAYFILE"), ("PLAYFILE,+1", "PLAYFILE"), ("PLAYFILE,1,2,3", "PLAYFILE")):
        ok, d = expect(cmd(ctx, body), [("ERR", ["bad_arg", nm])])
        if not ok:
            return FAIL, "%s: %s" % (body, d)
    for body, nm in (("LIST,1,5", "LIST"), ("FLIST,1,1", "FLIST"), ("PLAYFILE,3", "PLAYFILE"), ("PLAYFILE,3,1", "PLAYFILE")):
        ok, d = expect(cmd(ctx, body), [("ERR", ["bad_state", nm])])
        if not ok:
            return FAIL, "%s: %s" % (body, d)
    ok, d = expect(cmd(ctx, "NOSUCHCMD"), [("ERR", ["unknown_cmd", "NOSUCHCMD"])])
    if not ok:
        return FAIL, "NOSUCHCMD: " + d
    return PASS, "src=off: LIST/FLIST/PLAYFILE → bad_arg (синтаксис, 9 випадків) / bad_state (4 випадки), not_implemented немає; невідома команда → unknown_cmd"


def sc_off_controls(ctx):
    for nm in ("PLAY", "PAUSE", "TOGGLE", "STOP", "NEXT", "PREV", "FNEXT", "FPREV"):
        ok, d = expect(cmd(ctx, nm), [("ERR", ["bad_state", nm])])
        if not ok:
            return FAIL, "%s: %s" % (nm, d)
    return PASS, "керування при src=off → ERR,bad_state,<NAME> (8 команд), підтверджень нема"


def sc_hello(ctx):
    fr = cmd(ctx, "HELLO,%d" % PROTO_VER)
    ok, d = expect(fr, [("READY", [None, str(PROTO_VER)]), ("STATE", ["off", "idle", ctx.base["shuf"], ctx.base["rep"]]),
                        ("MEDIA", [None, None]), ("BT", [None, None]),
                        ("SCOPE", [ctx.base["scope"]]), ("AUTOSTART", [ctx.base["autostart"]]), ("LISTID", ["0", "0", "0", "0"])])  # M7b; v5: LISTID
    if not ok:
        return FAIL, "HELLO,%d: %s" % (PROTO_VER, d)
    if not fr[0].args[0]:
        return FAIL, "READY без версії прошивки"
    want = getattr(ctx.args, "fw", FW_VERSION)
    if fr[0].args[0] != want:
        return FAIL, "READY: fw=%s, очікувалось %s" % (fr[0].args[0], want)
    return PASS, "HELLO,%d → READY(fw=%s,proto=%d) + повний стан: %s" % (PROTO_VER, fr[0].args[0], PROTO_VER, fmt(fr[1:]))


def sc_hello_wrong_ver(ctx):
    """HELLO,1..5 (чужа proto_ver; v5 застаріла після M12b) → лише READY,<fw>,6: без STATE/MEDIA/BT і без ERR (Q2); HELLO,abc / HELLO, → bad_arg."""
    fw = None
    for ver in (1, 2, 3, 4, 5):
        fr = cmd(ctx, "HELLO,%d" % ver)
        ok, d = expect(fr, [("READY", [None, str(PROTO_VER)])])
        if not ok:
            return FAIL, "HELLO,%d: %s" % (ver, d)
        if not fr[0].args[0]:
            return FAIL, "READY без версії прошивки"
        fw = fr[0].args[0]
        if fw != getattr(ctx.args, "fw", FW_VERSION):
            return FAIL, "HELLO,%d: READY fw=%s, очікувалось %s" % (ver, fw, getattr(ctx.args, "fw", FW_VERSION))
    for body in ("HELLO,abc", "HELLO,"):
        ok2, d2 = expect(cmd(ctx, body), [("ERR", ["bad_arg", "HELLO"])])
        if not ok2:
            return FAIL, "%s: %s" % (body, d2)
    return PASS, "HELLO,1..5 → лише READY(fw=%s,proto=%d); HELLO,abc і HELLO, → ERR,bad_arg,HELLO" % (fw, PROTO_VER)


def sc_get(ctx):
    fr = cmd(ctx, "GET")
    ok, d = expect(fr, [("STATE", ["off", "idle", None, None]), ("MEDIA", [None, None]), ("BT", [None, None]),
                        ("SCOPE", [None]), ("AUTOSTART", [None]), ("LISTID", ["0", "0", "0", "0"])])  # M7b; v5: LISTID
    if not ok:
        return FAIL, d
    m, b = fr[1].args, fr[2].args
    if any(x not in ("0", "1") for x in m):
        return FAIL, "MEDIA має бути 0/1: " + fmt(fr)
    if b[0] not in ("connected", "disconnected"):
        return FAIL, "BT: перше поле connected|disconnected: " + fmt(fr)
    return PASS, "GET при src=off → STATE, MEDIA, BT, SCOPE, AUTOSTART (без TRACK/FOLDER/META/TIME): " + fmt(fr)


def sc_media_usb(ctx):
    """MEDIA usb: 0 у збірці без CH376S (Q1; STUB_USB_PRESENT=0). M4c2: у esp32dev_usb це присутність флешки (--usb-expected 0|1);
    фонова ініціалізація чіпа йде через ≈2–3 с після старту, тож до 10 с чекаємо на очікуване значення."""
    exp = str(ctx.args.usb_expected)
    got = ctx.base.get("usb")
    t0 = time.time()
    while got != exp and time.time() - t0 < 10.0:
        time.sleep(1.0)
        m = [f for f in cmd(ctx, "GET") if f.name == "MEDIA"]
        if m:
            got = m[-1].args[1]
    ctx.base["usb"] = got
    if got == exp:
        return PASS, "MEDIA usb=%s (як очікувалось)" % got
    return FAIL, "MEDIA usb=%s, очікувалось %s (без CH376S — STUB_USB_PRESENT=0; з esp32dev_usb — чи є флешка й чи пройшла фонова ініціалізація: DBG,usb,pres)" % (got, exp)


def sc_src_off_idem(ctx):
    mark = ctx.rx.count()
    send(ctx, "SRC,off")
    fr = silence(ctx, mark)
    return (PASS, "SRC,off при src=off — без події (STATE лише при зміні)") if not fr else (FAIL, "зайві кадри: " + fmt(fr))


def sc_src_usb(ctx):
    """SRC,usb без носія → STATE,usb,idle + ERR,no_media (Q1); повтор → лише ERR,no_media (Q7)."""
    if ctx.base.get("usb") == "1" and not ctx.args.usb_flash:
        return SKIP, "MEDIA usb=1 (флешка є?) — сценарій для usb=0; з флешкою запустіть з --usb-flash"
    if ctx.args.usb_flash:  # M4b4/M4c2: збірка esp32dev_usb з флешкою — MEDIA usb=1 і до, і після (присутність), SRC,usb відкриває том і скануює
        try:
            fr = cmd(ctx, "SRC,usb", first_wait=8.0, quiet=1.5, max_wait=30.0)
            names = [f.name for f in fr]
            if "ERR" in names:
                return FAIL, "SRC,usb з флешкою дав ERR: " + fmt(fr)
            st = [f for f in fr if f.name == "STATE" and f.args and f.args[0] == "usb"]
            if not st:
                return FAIL, "немає STATE,usb,*: " + fmt(fr)
            time.sleep(6.0)  # скан + старт
            media = [f for f in ctx.rx.since(0) if f.name == "MEDIA"][-1].args
            if media[1] != "1":
                return FAIL, "після скану очікувалось MEDIA usb=1, отримано " + ",".join(media)
            send(ctx, "SRC,off")
            time.sleep(2.0)
            media = [f for f in ctx.rx.since(0) if f.name == "MEDIA"][-1].args
            if media[1] != "1":  # M4c2: флешка в гнізді, тож після виходу з USB прапорець лишається 1 (раніше падав до 0)
                return FAIL, "після SRC,off очікувалось MEDIA usb=1 (флешка в гнізді), отримано " + ",".join(media)
            return PASS, "SRC,usb з флешкою: STATE,usb,..., MEDIA usb=1 і після скану, і після SRC,off (присутність, не «змонтовано»)"
        finally:
            send(ctx, "SRC,off")
            settle(ctx, 1.0)
    try:
        fr = cmd(ctx, "SRC,usb", first_wait=8.0, quiet=1.0, max_wait=15.0)  # відкриття без флешки ≈3 с
        ok, d = expect(fr, [("STATE", ["usb", "idle", ctx.base["shuf"], ctx.base["rep"]]), ("ERR", ["no_media"])])
        if not ok:
            return FAIL, "SRC,usb: " + d
        ok, d = expect(cmd(ctx, "SRC,usb", first_wait=8.0, quiet=1.0, max_wait=15.0), [("ERR", ["no_media"])])  # повтор пробує відкрити том знову (≈3 с)
        if not ok:
            return FAIL, "повторне SRC,usb: " + d
        return PASS, "SRC,usb без носія → STATE,usb,idle + ERR,no_media; повтор → лише ERR,no_media"
    finally:
        send(ctx, "SRC,off")
        settle(ctx, 1.0)


def sc_src_sd_nomedia(ctx):
    if ctx.base.get("sd") != "0":
        return SKIP, "картка SD вставлена; для сценарію витягніть її й запустіть: --only src_sd_nomedia"
    try:
        fr = cmd(ctx, "SRC,sd")
        ok, d = expect(fr, [("STATE", ["sd", "idle", ctx.base["shuf"], ctx.base["rep"]]), ("ERR", ["no_media"])])
        return (PASS, "SRC,sd без картки → STATE,sd,idle + ERR,no_media") if ok else (FAIL, "SRC,sd: " + d)
    finally:
        send(ctx, "SRC,off")
        settle(ctx, 1.0)


def sc_src_sd_nomedia_repeat(ctx):
    """РУЧНИЙ, потребує вийнятої картки SD: двічі SRC,sd → двічі ERR,no_media, один STATE,sd,idle (Q7)."""
    if ctx.base.get("sd") != "0":
        return SKIP, "потребує вийнятої картки SD: витягніть її й запустіть: --only src_sd_nomedia_repeat"
    try:
        fr = cmd(ctx, "SRC,sd")
        ok, d = expect(fr, [("STATE", ["sd", "idle", ctx.base["shuf"], ctx.base["rep"]]), ("ERR", ["no_media"])])
        if not ok:
            return FAIL, "1-ше SRC,sd: " + d
        fr = cmd(ctx, "SRC,sd")
        ok, d = expect(fr, [("ERR", ["no_media"])])
        if not ok:
            return FAIL, "2-ге SRC,sd (очікувався лише ERR,no_media, без повторного STATE): " + d
        return PASS, "SRC,sd двічі без картки → ERR,no_media двічі, STATE,sd,idle один раз"
    finally:
        send(ctx, "SRC,off")
        settle(ctx, 1.0)


def sc_shuf_rep(ctx):
    s0, r0 = ctx.base["shuf"], ctx.base["rep"]
    s1 = "1" if s0 == "0" else "0"
    r1 = "2" if r0 != "2" else "1"
    steps = [("SHUF," + s1, [s1, r0]), ("REP," + r1, [s1, r1]), ("SHUF," + s0, [s0, r1]), ("REP," + r0, [s0, r0])]
    try:
        for body, (sh, rp) in steps:
            ok, d = expect(cmd(ctx, body), [("STATE", ["off", "idle", sh, rp])])
            if not ok:
                return FAIL, "%s: %s" % (body, d)
        mark = ctx.rx.count()
        send(ctx, "SHUF," + s0)  # те саме значення — події нема
        fr = silence(ctx, mark)
        if fr:
            return FAIL, "SHUF без зміни дав кадри: " + fmt(fr)
        return PASS, "SHUF/REP звітуються STATE,off,idle,<shuf>,<rep> при кожній зміні й лише при зміні; початкові значення відновлено"
    finally:
        for b in ("SHUF," + s0, "REP," + r0):
            send(ctx, b)
        settle(ctx, 0.5)


LVL_OK = ["LVL,sd,-20", "LVL,bt,-40", "LVL,usb,-1", "LVL,sd,0"]
# M6c: EQ видалено з контракту (v3) — будь-який кадр EQ має давати ERR,unknown_cmd,EQ, незалежно від аргументів
EQ_GONE = ["EQ,3,0,0,0,3", "EQ", "EQ,1,2,3,4", "EQ,1,2,3,4,x", "EQ,12,12,12,12,12", "EQ,1,2,3,4,5,6"]
LVL_BAD = ["LVL", "LVL,sd", "LVL,sd,-20,1", "LVL,off,-10", "LVL,SD,-10", "LVL,,-10", "LVL,sd,x", "LVL,sd,",
           "LVL,sd,-41", "LVL,sd,1", "LVL,sd,+0", "LVL,sd,-2.5"]


def reset_audio(ctx):
    for b in ("LVL,bt,0", "LVL,sd,0", "LVL,usb,0"):
        send(ctx, b)
    settle(ctx, 0.3)


def get_unchanged(ctx):
    """GET після LVL: у STATE/MEDIA/BT нічого не додано, shuf/rep ті самі."""
    fr = cmd(ctx, "GET")
    ok, d = expect(fr, [("STATE", ["off", "idle", ctx.base["shuf"], ctx.base["rep"]]), ("MEDIA", [None, None]), ("BT", [None, None]),
                        ("SCOPE", [ctx.base["scope"]]), ("AUTOSTART", [ctx.base["autostart"]]), ("LISTID", ["0", "0", "0", "0"])])  # M7b; v5: LISTID
    if not ok:
        return False, "GET після LVL: " + d
    if len(fr[0].args) != 4 or len(fr[1].args) != 2:
        return False, "у STATE/MEDIA з'явились зайві поля: " + fmt(fr)
    return True, ""


def sc_eq_lvl(ctx):
    """LVL (v3): валідні кадри пачкою, як після HELLO у S3 → тиша (підтверджень і подій немає); GET без змін."""
    try:
        mark = ctx.rx.count()
        for body in LVL_OK:
            send(ctx, body)
        fr = silence(ctx, mark, 1.0)
        if fr:
            return FAIL, "валідні LVL дали кадри (мало бути тихо): " + fmt(fr)
        ok, d = get_unchanged(ctx)
        if not ok:
            return FAIL, d
        return PASS, "%d валідних LVL при src=off — тиша, GET без змін (значення дивись у UART0: DBG,lvl)" % len(LVL_OK)
    finally:
        reset_audio(ctx)


def sc_eq_lvl_bad(ctx):
    """LVL (v3): неправильна арність, не число, поза діапазоном, невідомий слот → ERR,bad_arg,LVL; кадри EQ → ERR,unknown_cmd,EQ."""
    try:
        for body in LVL_BAD:
            ok, d = expect(cmd(ctx, body), [("ERR", ["bad_arg", "LVL"])])
            if not ok:
                return FAIL, "%s: %s" % (body, d)
        for body in EQ_GONE:
            ok, d = expect(cmd(ctx, body), [("ERR", ["unknown_cmd", "EQ"])])
            if not ok:
                return FAIL, "%s: %s" % (body, d)
        ok, d = get_unchanged(ctx)
        if not ok:
            return FAIL, d
        return PASS, "%d некоректних LVL → ERR,bad_arg,LVL; %d кадрів EQ → ERR,unknown_cmd,EQ; стан не змінився" % (
            len(LVL_BAD), len(EQ_GONE))
    finally:
        reset_audio(ctx)


# ---------------------------------------------------------------- M7a: BTPAIR / BTFORGET (без телефона)
def cmd_only(ctx, body, names, wait=1.2):
    """Шле команду, чекає wait с і повертає кадри після неї лише з іменами names (шум TIME/META/TRACK тощо відкидається)."""
    mark = ctx.rx.count()
    send(ctx, body)
    time.sleep(wait)
    return [f for f in non_hb(ctx.rx.since(mark)) if f.name in names]


def sc_bt_pair_state(ctx):
    """BTPAIR при src=off і при src=sd → ERR,bad_state,BTPAIR (без подій BT)."""
    ok, d = expect(cmd(ctx, "BTPAIR"), [("ERR", ["bad_state", "BTPAIR"])])
    if not ok:
        return FAIL, "BTPAIR при src=off: " + d
    try:
        send(ctx, "SRC,sd")
        time.sleep(2.5)  # з карткою — скан/відтворення (TIME/TRACK відкидаємо), без картки — STATE,sd,idle + ERR,no_media
        fr = cmd_only(ctx, "BTPAIR", ("ERR", "BT"))
        ok, d = expect(fr, [("ERR", ["bad_state", "BTPAIR"])])
        if not ok:
            return FAIL, "BTPAIR при src=sd: " + d
    finally:
        send(ctx, "SRC,off")
        settle(ctx, 1.5)
    return PASS, "BTPAIR при src=off і src=sd → ERR,bad_state,BTPAIR, подій BT немає"


def sc_bt_forget(ctx):
    """BTFORGET в будь-якому стані → одна BT,disconnected, (без телефона). При src=off ключі стираються відкладено — при наступному SRC,bt."""
    try:
        for label in ("src=off", "src=off (повторно)"):
            fr = cmd(ctx, "BTFORGET")
            ok, d = expect(fr, [("BT", ["disconnected", ""])])
            if not ok:
                return FAIL, "BTFORGET при %s: %s" % (label, d)
        send(ctx, "SRC,bt")  # відкладене стирання ключів виконується тут (деталі — UART0, hwcheck_M7a.md)
        settle(ctx, 2.0)
        fr = cmd(ctx, "BTFORGET")
        ok, d = expect(fr, [("BT", ["disconnected", ""])])
        if not ok:
            return FAIL, "BTFORGET при src=bt: " + d
        mark = ctx.rx.count()
        send(ctx, "SRC,off")
        time.sleep(1.5)
        fr = non_hb(ctx.rx.since(mark))
        ok, d = expect(fr, [("STATE", ["off", "idle", ctx.base["shuf"], ctx.base["rep"]])])
        if not ok:
            return FAIL, "вихід із src=bt після BTFORGET (вікна пари не було → без BT,disconnected,): " + d
        return PASS, "BTFORGET при src=off (двічі) і при src=bt → BT,disconnected, один раз кожного разу; вихід із bt без зайвих подій"
    finally:
        send(ctx, "SRC,off")
        settle(ctx, 1.0)


def sc_bt_pair(ctx):
    """SRC,bt → BTPAIR → BT,pairing,; повторний BTPAIR без події; BTFORGET у вікні → BT,disconnected,; SRC,off закриває вікно → BT,disconnected, + STATE."""
    try:
        ok, d = expect(cmd(ctx, "BTFORGET"), [("BT", ["disconnected", ""])])  # чистий старт без збереженого телефона
        if not ok:
            return FAIL, "підготовка (BTFORGET при src=off): " + d
        fr = cmd(ctx, "SRC,bt", first_wait=3.0, quiet=1.0)
        if any(f.name == "BT" for f in fr) or not any(f.name == "STATE" and f.args[:2] == ["bt", "idle"] for f in fr):
            return FAIL, "SRC,bt: очікувався STATE,bt,idle без подій BT (телефон поблизу вимкнено?): " + fmt(fr)
        fr = cmd(ctx, "BTPAIR")
        ok, d = expect(fr, [("BT", ["pairing", ""])])
        if not ok:
            return FAIL, "BTPAIR при src=bt: " + d
        mark = ctx.rx.count()
        send(ctx, "BTPAIR")
        fr = silence(ctx, mark, 1.0)
        if fr:
            return FAIL, "повторний BTPAIR у вікні дав кадри (лише перезапуск таймера): " + fmt(fr)
        ok, d = expect(cmd(ctx, "BTFORGET"), [("BT", ["disconnected", ""])])
        if not ok:
            return FAIL, "BTFORGET у вікні пари: " + d
        mark = ctx.rx.count()
        send(ctx, "SRC,off")
        time.sleep(1.5)
        fr = non_hb(ctx.rx.since(mark))
        ok, d = expect(fr, [("BT", ["disconnected", ""]), ("STATE", ["off", "idle", ctx.base["shuf"], ctx.base["rep"]])])
        if not ok:
            return FAIL, "вихід із src=bt при відкритому вікні (BT,disconnected, потім STATE): " + d
        return PASS, "BTPAIR → BT,pairing, (один раз); повтор — тиша; BTFORGET → BT,disconnected,; SRC,off закрив вікно → BT,disconnected, + STATE"
    finally:
        send(ctx, "SRC,off")
        settle(ctx, 1.0)


# ---------------------------------------------------------------- M7b: SCOPE / AUTOSTART
def flip(v):
    return "1" if v == "0" else "0"


def sc_scope_autostart(ctx):
    """SCOPE/AUTOSTART без носія: відлуння лише при зміні (без TRACK при src=off), те саме значення — тиша, bad_arg не змінює стан, повний стан на GET."""
    s0, a0 = ctx.base["scope"], ctx.base["autostart"]
    s1, a1 = flip(s0), flip(a0)
    try:
        for body, ev, val in (("SCOPE," + s1, "SCOPE", s1), ("AUTOSTART," + a1, "AUTOSTART", a1),
                              ("SCOPE," + s0, "SCOPE", s0), ("AUTOSTART," + a0, "AUTOSTART", a0)):
            ok, d = expect(cmd(ctx, body), [(ev, [val])])  # лише відлуння: src=off, TRACK не шлеться
            if not ok:
                return FAIL, "%s: %s" % (body, d)
        for body in ("SCOPE," + s0, "AUTOSTART," + a0):  # те саме значення — події немає
            mark = ctx.rx.count()
            send(ctx, body)
            fr = silence(ctx, mark)
            if fr:
                return FAIL, "%s без зміни дав кадри: %s" % (body, fmt(fr))
        ok, d = expect(cmd(ctx, "SCOPE,2"), [("ERR", ["bad_arg", "SCOPE"])])
        if not ok:
            return FAIL, "SCOPE,2: " + d
        ok, d = expect(cmd(ctx, "AUTOSTART,x"), [("ERR", ["bad_arg", "AUTOSTART"])])
        if not ok:
            return FAIL, "AUTOSTART,x: " + d
        # повний стан після зміни: GET і HELLO віддають нові значення в порядку STATE, MEDIA, BT, SCOPE, AUTOSTART, LISTID (v5)
        send(ctx, "SCOPE," + s1)
        send(ctx, "AUTOSTART," + a1)
        settle(ctx, 0.6)
        for body in ("GET", "HELLO,%d" % PROTO_VER):
            fr = cmd(ctx, body)
            tail = fr[-6:]  # HELLO додає ще READY попереду (v5: шість кадрів, останній LISTID)
            ok, d = expect(tail, [("STATE", ["off", "idle", None, None]), ("MEDIA", [None, None]), ("BT", [None, None]),
                                  ("SCOPE", [s1]), ("AUTOSTART", [a1]), ("LISTID", ["0", "0", "0", "0"])])
            if not ok:
                return FAIL, "%s після зміни: %s" % (body, d)
        return PASS, "SCOPE/AUTOSTART: відлуння лише при зміні, bad_arg без наслідків, повний стан (scope=%s autostart=%s) на GET і HELLO" % (s1, a1)
    finally:
        send(ctx, "SCOPE," + s0)
        send(ctx, "AUTOSTART," + a0)
        settle(ctx, 0.6)


def num(frames, name):
    """Перший кадр name з frames → список аргументів або None."""
    for f in frames:
        if f.name == name:
            return f.args
    return None


def sd_info(ctx):
    """GET при активному SD → (TRACK[n,total], FOLDER[name,count]) або None."""
    fr = cmd(ctx, "GET")
    t, fo = num(fr, "TRACK"), num(fr, "FOLDER")
    return (t, fo) if t and fo else None


def sc_scope_nav(ctx):
    """З карткою SD (≥2 папки з треками): SCOPE 0→1→0, TRACK у папці, NEXT/PREV по колу, FNEXT/FPREV, shuffle лише в папці."""
    if ctx.base.get("sd") != "1":
        return SKIP, "картки SD немає (MEDIA sd=0) — вставте картку з ≥2 папками з треками"
    s0 = ctx.base["scope"]
    try:
        send(ctx, "SHUF,0")
        send(ctx, "REP,2")  # цикл, щоб NEXT/PREV не впиралися в stop
        send(ctx, "SCOPE,0")
        settle(ctx, 0.5)
        mark = ctx.rx.count()
        send(ctx, "SRC,sd")
        t0 = time.monotonic()
        info = None
        while time.monotonic() - t0 < 40.0:  # скан великої картки може тривати
            time.sleep(1.0)
            fr = ctx.rx.since(mark)
            if any(f.name == "STATE" and f.args[:2] == ["sd", "idle"] for f in fr):
                return FAIL, "SRC,sd → idle (картка порожня?): " + fmt(non_hb(fr))
            if any(f.name == "STATE" and f.args[:2] in (["sd", "play"], ["sd", "stop"], ["sd", "pause"]) for f in fr):
                info = sd_info(ctx)
                break
        if not info:
            return FAIL, "SRC,sd не дійшов до play/stop за 40 с"
        (n_all, total_all), (fname, fcnt) = info[0], info[1]
        total_all, fcnt = int(total_all), int(fcnt)
        # знайти папку з ≥2 треками, менш ніж увесь носій (потрібні ≥2 папки з треками)
        if fcnt >= total_all:
            return FAIL, "на картці одна папка з треками (FOLDER %s=%d з %d) — потрібні ≥2 папки" % (fname, fcnt, total_all)
        if fcnt < 2:
            for _ in range(12):
                send(ctx, "FNEXT")
                settle(ctx, 0.8)
                info = sd_info(ctx)
                if info and int(info[1][1]) >= 2:
                    break
            else:
                return FAIL, "не знайдено папку з ≥2 треками (FNEXT ×12)"
            (n_all, total_all), (fname, fcnt) = info[0], info[1]
            total_all, fcnt = int(total_all), int(fcnt)
        # 1) SCOPE 0→1: відлуння, одразу TRACK у папці
        fr = cmd(ctx, "SCOPE,1")
        ok, d = expect(fr[:2], [("SCOPE", ["1"]), ("TRACK", [None, None])])
        if not ok:
            return FAIL, "SCOPE,1 → очікувалось SCOPE,1 і одразу TRACK: " + fmt(fr)
        n1, t1 = int(fr[1].args[0]), int(fr[1].args[1])
        if t1 != fcnt or not 1 <= n1 <= t1:
            return FAIL, "TRACK при scope=1: %d з %d, а у папці %s %d треків" % (n1, t1, fname, fcnt)
        # 2) NEXT по колу в межах папки: fcnt кроків повертають на початок, TRACK — номер у папці, FOLDER не змінюється
        cur = n1
        for i in range(fcnt):
            fr = cmd(ctx, "NEXT")
            t = num(fr, "TRACK")
            fo = num(fr, "FOLDER")
            if not t or int(t[1]) != fcnt or fo and fo[0] != fname:
                return FAIL, "NEXT #%d вийшов із папки або TRACK з іншим «всього», ніж у папці: %s" % (i + 1, fmt(fr))
            exp = cur % fcnt + 1
            if int(t[0]) != exp:
                return FAIL, "NEXT #%d: TRACK %s, очікувалось %d (по колу в папці)" % (i + 1, t[0], exp)
            cur = exp
            settle(ctx, 0.3)
        if cur != n1:
            return FAIL, "після %d NEXT не повернулись на початок папки (%d ≠ %d)" % (fcnt, cur, n1)
        # 3) PREV (позиція < 3 с → попередній у папці, по колу)
        fr = cmd(ctx, "PREV")
        t = num(fr, "TRACK")
        exp = (n1 - 2) % fcnt + 1
        if not t or int(t[0]) != exp or int(t[1]) != fcnt:
            return FAIL, "PREV: очікувалось TRACK,%d,%d, отримано %s" % (exp, fcnt, fmt(fr))
        settle(ctx, 0.3)
        # 4) FNEXT/FPREV: перший трек іншої папки, набір = нова папка
        fr = cmd(ctx, "FNEXT")
        t, fo = num(fr, "TRACK"), num(fr, "FOLDER")
        if not t or not fo or t[0] != "1" or t[1] != fo[1]:
            return FAIL, "FNEXT: очікувалось TRACK,1,<треків папки> і FOLDER: " + fmt(fr)
        f2, c2 = fo[0], int(fo[1])
        if f2 == fname and total_all > fcnt:
            return FAIL, "FNEXT лишив ту саму папку: " + fmt(fr)
        settle(ctx, 0.5)
        for i in range(c2 + 1):  # c2+1 кроків: перетнули б межу папки, якщо набір не нова папка
            fr = cmd(ctx, "NEXT")
            fo, t = num(fr, "FOLDER"), num(fr, "TRACK")
            if (fo and fo[0] != f2) or not t or int(t[1]) != c2:
                return FAIL, "після FNEXT набір не = нова папка (%s): %s" % (f2, fmt(fr))
            settle(ctx, 0.3)
        fr = cmd(ctx, "FPREV")
        t, fo = num(fr, "TRACK"), num(fr, "FOLDER")
        if not t or not fo or t[0] != "1" or fo[0] != fname:
            return FAIL, "FPREV: очікувалось TRACK,1,.. у папці %s: %s" % (fname, fmt(fr))
        settle(ctx, 0.5)
        # 5) shuffle лише по папці: fcnt-1 NEXT відвідують усі інші треки папки рівно по разу
        send(ctx, "SHUF,1")
        settle(ctx, 0.6)
        info = sd_info(ctx)
        start = int(info[0][0])
        seen = {start}
        for i in range(fcnt - 1):
            fr = cmd(ctx, "NEXT")
            t, fo = num(fr, "TRACK"), num(fr, "FOLDER")
            if not t or int(t[1]) != fcnt or (fo and fo[0] != fname):
                return FAIL, "shuffle NEXT #%d вийшов із папки: %s" % (i + 1, fmt(fr))
            if int(t[0]) in seen:
                return FAIL, "shuffle NEXT #%d: повтор треку %s до закінчення кола (бачили %s)" % (i + 1, t[0], sorted(seen))
            seen.add(int(t[0]))
            settle(ctx, 0.3)
        if seen != set(range(1, fcnt + 1)):
            return FAIL, "shuffle не покрив папку: %s з %d" % (sorted(seen), fcnt)
        # 6) SCOPE 1→0: відлуння і TRACK у всьому списку
        fr = cmd(ctx, "SCOPE,0")
        ok, d = expect(fr[:2], [("SCOPE", ["0"]), ("TRACK", [None, str(total_all)])])
        if not ok:
            return FAIL, "SCOPE,0: " + d
        return PASS, "scope 0→1→0 на %d трек. носії, папка %s (%d): TRACK у папці, NEXT/PREV по колу, FNEXT/FPREV → %s (%d), shuffle без повторів у папці" % (
            total_all, fname, fcnt, f2, c2)
    finally:
        for b in ("SHUF," + ctx.base["shuf"], "REP," + ctx.base["rep"], "SCOPE," + s0, "SRC,off"):
            send(ctx, b)
            settle(ctx, 0.3)
        settle(ctx, 1.0)


def sc_meta_escape(ctx):
    exp = ctx.args.expect_title
    if not exp:
        return SKIP, "не задано --expect-title (див. hwcheck_M5c4.md, сценарій META)"
    if ctx.base.get("sd") != "1":
        return SKIP, "картка SD не змонтована"
    found = None
    try:
        mark = ctx.rx.count()
        send(ctx, "SRC,sd")
        t_end = time.monotonic() + 25
        nexts = 0
        seen = 0
        while time.monotonic() < t_end and not found:
            time.sleep(0.25)
            for f in non_hb(ctx.rx.since(mark)):
                if f.name == "META" and len(f.args) == 3 and f.args[1] == exp:
                    found = f
                    break
            frs = non_hb(ctx.rx.since(mark))
            st = [f for f in frs if f.name == "STATE" and f.args[0] == "sd"]
            if not found and st and st[-1].args[1] in ("play", "stop") and len(frs) == seen and nexts < ctx.args.max_next:
                nexts += 1  # скан завершено, а потрібного треку ще не було — наступний
                send(ctx, "NEXT")
                time.sleep(1.0)
            seen = len(frs)
        if not found:
            return FAIL, "META з назвою %r не отримано (отримано META: %s)" % (
                exp, fmt([f for f in non_hb(ctx.rx.since(mark)) if f.name == "META"][:6]))
        raw = found.raw
        if raw.count(b",") != 3:
            return FAIL, "у META сира кома у полі: %r" % raw
        for ch, esc in ((",", b"%2C"), ("%", b"%25"), ("$", b"%24")):
            if ch in exp and esc not in raw:
                return FAIL, "символ %r не екрановано (%s) у %r" % (ch, esc.decode(), raw)
        run = ""
        for ch in exp:
            if ch in ",%$*" or ord(ch) < 0x20:
                break
            run += ch
        if run and any(ord(c) > 0x7F for c in run) and run.encode("utf-8") not in raw:
            return FAIL, "кирилиця/не-ASCII не передана як є: %r" % raw
        if len(raw) + 2 > MAX_FRAME:  # raw = тіло*XX без '$' і LF
            return FAIL, "кадр META довший за 255 Б"
        return PASS, "META з назвою %r: екранування й UTF-8 коректні (%d Б)" % (exp, len(raw) + 2)
    finally:
        send(ctx, "SRC,off")
        settle(ctx, 1.5)


def sc_final(ctx):
    with ctx.rx.lock:
        hb = [f for f in ctx.rx.frames if f.name == "HB"]
    seqs = [int(f.args[0]) for f in hb]
    gaps = [(a, b) for a, b in zip(seqs, seqs[1:]) if (a + 1) % 65536 != b]
    bad = []
    if ctx.rx.bad:
        bad.append("биті/завеликі кадри від модуля: %d" % ctx.rx.bad)
    if ctx.rx.max_len > MAX_FRAME:
        bad.append("кадр модуля %d Б > 255" % ctx.rx.max_len)
    if gaps:
        bad.append("пропуски seq HB: %s" % gaps[:5])
    if bad:
        return FAIL, "; ".join(bad)
    return PASS, "увесь прогін: %d HB без пропусків seq, усі кадри модуля валідні (макс. %d Б)" % (len(hb), ctx.rx.max_len)


SCENARIOS = [
    ("hb", sc_hb),
    ("precond", sc_precond),
    ("bad_checksum", sc_bad_checksum),
    ("oversize", sc_oversize),
    ("no_dollar", sc_no_dollar),
    ("resync", sc_resync),
    ("unknown_cmd", sc_unknown_cmd),
    ("bad_arg", sc_bad_arg),
    ("not_implemented", sc_not_implemented),
    ("off_controls", sc_off_controls),
    ("hello", sc_hello),
    ("hello_wrong_ver", sc_hello_wrong_ver),
    ("get", sc_get),
    ("media_usb", sc_media_usb),
    ("src_off_idem", sc_src_off_idem),
    ("src_usb", sc_src_usb),
    ("src_sd_nomedia", sc_src_sd_nomedia),
    ("src_sd_nomedia_repeat", sc_src_sd_nomedia_repeat),
    ("shuf_rep", sc_shuf_rep),
    ("eq_lvl", sc_eq_lvl),
    ("eq_lvl_bad", sc_eq_lvl_bad),
    ("bt_pair_state", sc_bt_pair_state),
    ("bt_forget", sc_bt_forget),
    ("bt_pair", sc_bt_pair),
    ("scope_autostart", sc_scope_autostart),
    ("scope_nav", sc_scope_nav),
    ("meta_escape", sc_meta_escape),
    ("final", sc_final),
]


def main(argv=None):
    ap = argparse.ArgumentParser(description="M5c4/M7b: перевірка UART-протоколу модуля (UART1, 921600 8N1), proto_ver=6")
    ap.add_argument("port", nargs="?", help="COM-порт USB-UART адаптера, напр. COM7")
    ap.add_argument("--baud", type=int, default=921600)
    ap.add_argument("--fw", default=FW_VERSION, help="очікувана версія прошивки в READY (за замовч. %s)" % FW_VERSION)
    ap.add_argument("--only", help="імена сценаріїв через кому (precond додається автоматично)")
    ap.add_argument("--list", action="store_true", help="показати сценарії й вийти")
    ap.add_argument("--usb-expected", type=int, default=0, choices=(0, 1), help="очікуване MEDIA usb (0 без CH376S)")
    ap.add_argument("--usb-flash", action="store_true", help="M4b4: у гнізді CH376S є флешка з mp3 (сценарій src_usb перевіряє відкриття, скан і MEDIA usb)")
    ap.add_argument("--expect-title", help="очікувана назва треку (імʼя файлу без .mp3) для сценарію meta_escape")
    ap.add_argument("--max-next", type=int, default=5, help="скільки разів NEXT шукати трек для meta_escape")
    args = ap.parse_args(argv)

    if args.list:
        for n, f in SCENARIOS:
            print("%-16s %s" % (n, (f.__doc__ or "").strip()))
        return 0
    if not args.port:
        ap.error("потрібен COM-порт (напр. COM7)")
    if serial is None:
        print("Потрібен pyserial:  pip install pyserial")
        return 2
    try:
        ser = serial.Serial(args.port, args.baud, timeout=0.05, write_timeout=2)
    except Exception as e:  # noqa: BLE001
        print("Не вдалось відкрити %s: %s" % (args.port, e))
        return 2

    rx = Rx(ser)
    rx.start()
    ctx = Ctx(ser, rx, args)
    only = set(args.only.split(",")) | {"precond"} if args.only else None
    fails = 0
    t0 = time.monotonic()
    try:
        for name, fn in SCENARIOS:
            if only and name not in only and name != "final":
                continue
            if name not in ("hb", "precond", "final") and not ctx.base:
                print("[SKIP] %-16s немає передумови" % name)
                continue
            try:
                st, det = fn(ctx)
            except Exception as e:  # noqa: BLE001
                st, det = FAIL, "виняток: %r" % e
            print("[%s] %-16s %s" % (st, name, det))
            sys.stdout.flush()
            if st == FAIL:
                fails += 1
                if name == "precond":
                    print("Передумова не виконана — подальші сценарії безглузді (S3 відключено? модуль у src=off?).")
                    return 2
    finally:
        try:
            send(ctx, "SRC,off")
            time.sleep(0.3)
        except Exception:  # noqa: BLE001
            pass
        rx.stop_flag = True
        rx.join(1.0)
        ser.close()
    print("\nПідсумок: %s (FAIL: %d), %.0f с; кадрів від модуля: %d, биті: %d" % (
        "УСПІХ" if not fails else "ПРОВАЛ", fails, time.monotonic() - t0, rx.count(), rx.bad))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
