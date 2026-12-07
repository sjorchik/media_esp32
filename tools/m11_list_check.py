#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""M11d: перевірка списку файлів (LIST / FLIST / LISTID / PLAYFILE, proto_ver=5) на залізі по UART1.

Підключення (як у m5c4_frames.py): USB-UART адаптер (3,3 В): адаптер TX -> GPIO32 (RX модуля), адаптер RX <- GPIO33 (TX модуля),
спільна земля, 921600 8N1. S3 має бути ВІДКЛЮЧЕНИЙ від GPIO32/33. Збірка esp32dev_usb, у гнізді SD є картка з mp3 (--src sd)
або флешка з mp3 (--src usb). Телефон підключений і грає (це нормальний режим), більше нічого.

Запуск:
  python tools/m11_list_check.py COMx --src sd|usb [--samples 12] [--seed 1] [--no-play] [--fw 1.1.0] [--baud 921600] [--list-timeout 60]
  python tools/m11_list_check.py --selftest          (імітований модуль у самому скрипті, без порту й заліза)

Що робить: SRC,off -> SRC,<src> -> чекає LISTID != 0 (поки йде HB; фіксованого короткого таймера немає, мʼякий ліміт --list-timeout, 60 с)
-> HELLO,5 -> LIST,<перший>,32 сторінками (один запит у польоті, таймаут 500 мс, до 2 повторів) -> FLIST,<перший>,8 сторінками
-> PLAYFILE,<n>,<id> для вибірки (перший і останній трек кожної папки + випадкові) -> перевірки помилок -> SRC,off.
Кадри LIST/FLIST розбираються власним розбором (у Python немає ліміту kMaxArgs=8), екранування за розд. 2 контракту.
Сума XOR, збирання кадрів і приймач беруться з m5c4_frames.py (make_frame, Rx, collect), не дублюються.
Підсумок: таблиця «перевірка -> значення -> поріг -> PASS/FAIL/INFO/SKIP». Код виходу: 0 — усі ОБОВʼЯЗКОВІ рядки PASS;
1 — є FAIL або обовʼязковий рядок не PASS (SKIP); 2 — немає порту/pyserial/HB. Лог кожного запуску: logs/m11_list_<час>.log.
Увага: PLAYFILE пише резюме в NVS модуля (шлях треку), як будь-який старт треку; SCOPE/SHUF/REP/AUTOSTART скрипт не змінює.
"""
import argparse
import datetime
import os
import random
import re
import sys
import threading
import time
from types import SimpleNamespace

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import m5c4_frames as M  # noqa: E402

PASS, FAIL, SKIP, INFO = M.PASS, M.FAIL, M.SKIP, M.INFO
LIST_PAGE = 32          # макс. кількість у запиті LIST (контракт)
FLIST_PAGE = 8          # кількість у запиті FLIST (як у прикладі контракту; сторінок буде більше)
REQ_TIMEOUT = 0.5       # таймаут запиту, с (контракт: 500 мс)
REQ_RETRIES = 2         # повторів (контракт: до 2)
TRACK_NAME_MAX = 96     # байтів імені треку (до екранування)
FOLDER_NAME_MAX = 48    # байтів імені папки
HB_GAP = 3.0            # розрив HB, який фіксуємо як INFO «лінк», с

# ---------------------------------------------------------------- назви рядків таблиці (порядок = порядок виводу)
R_HB = "лінк: HB отримано"
R_READY = "SRC -> LISTID != 0 у межах ліміту"
R_ORDER = "LISTID перед першим TRACK"
R_H1 = "HELLO,5 -> READY,<fw>,5 першим кадром"
R_H2 = "HELLO,5: повний стан, порядок із LISTID"
R_H3 = "LISTID у HELLO = LISTID зі скану"
R_L_PAGES = "LIST: усі сторінки отримано й розібрано"
R_L_HOLE = "LIST: номери без дірок"
R_L_DUP = "LIST: номери без дублів"
R_L_SUM = "LIST: Σ імен = треків (LISTID)"
R_L_NAMES = "LIST: імена <=96 Б, UTF-8"
R_L_ID = "LIST: id сторінок = LISTID"
R_F_PAGES = "FLIST: усі сторінки отримано й розібрано"
R_F_RANGE = "FLIST: діапазони суцільні, перша з 1"
R_F_SUM = "FLIST: Σ кількостей = треків"
R_F_COUNT = "FLIST: число папок = LISTID.папок"
R_F_NAMES = "FLIST: імена <=48 Б, UTF-8"
R_F_ID = "FLIST: id сторінок = LISTID"
R_P_TRACK = "PLAYFILE: TRACK = n за SCOPE"
R_P_FOLDER = "PLAYFILE: FOLDER = рядок FLIST"
R_P_REPEAT = "PLAYFILE: той самий n без TRACK/FOLDER/META"
R_E_LIST = "LIST,<треків+1>,1 -> bad_arg"
R_E_PF0 = "PLAYFILE,0 -> bad_arg"
R_E_STALE = "PLAYFILE,n,<чужий id> -> stale_list"
R_XOR = "кадри модуля: суми XOR валідні, <=255 Б"
R_I_TIME = "час повного завантаження списку"
R_I_LAT = "затримка сторінки LIST/FLIST p50/p95"
R_I_RETRY = "повтори запитів / втрачені сторінки"
R_I_START = "затримка старту PLAYFILE (до TRACK) p50/p95"
R_I_SCAN = "скан: STATE,<src>,scan / LISTID після SRC"
R_I_TRUNC = "LISTID.обрізано"
R_I_STABLE = "LISTID протягом прогону"
R_I_HB = "лінк: розриви HB > 3 с"
R_ORDER_ALL = [R_HB, R_READY, R_ORDER, R_H1, R_H2, R_H3, R_L_PAGES, R_L_HOLE, R_L_DUP, R_L_SUM, R_L_NAMES, R_L_ID,
               R_F_PAGES, R_F_RANGE, R_F_SUM, R_F_COUNT, R_F_NAMES, R_F_ID, R_P_TRACK, R_P_FOLDER, R_P_REPEAT,
               R_E_LIST, R_E_PF0, R_E_STALE, R_XOR, R_I_TIME, R_I_LAT, R_I_RETRY, R_I_START, R_I_SCAN, R_I_TRUNC,
               R_I_STABLE, R_I_HB]
INFO_ROWS = {R_I_TIME, R_I_LAT, R_I_RETRY, R_I_START, R_I_SCAN, R_I_TRUNC, R_I_STABLE, R_I_HB}
PLAY_ROWS = {R_P_TRACK, R_P_FOLDER, R_P_REPEAT, R_E_PF0, R_E_STALE}  # потребують PLAYFILE: при --no-play = SKIP


# ---------------------------------------------------------------- вивід і лог
class Out:
    """print + файл логу (UTF-8). log() — лише в файл."""

    def __init__(self, path):
        self.path = path
        os.makedirs(os.path.dirname(path), exist_ok=True)
        self.f = open(path, "w", encoding="utf-8")

    def __call__(self, msg=""):
        print(msg)
        self.f.write(msg + "\n")
        self.f.flush()
        sys.stdout.flush()

    def log(self, msg):
        self.f.write(msg + "\n")
        self.f.flush()

    def close(self):
        self.f.close()


def new_log_path():
    ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    return os.path.normpath(os.path.join(HERE, "..", "logs", "m11_list_%s.log" % ts))


class Table:
    def __init__(self, out, no_play=False):
        self.rows = []
        self.out = out
        self.no_play = no_play

    def add(self, name, value, thr, status):
        mand = name not in INFO_ROWS and not (self.no_play and name in PLAY_ROWS)
        self.rows = [r for r in self.rows if r["name"] != name]
        self.rows.append(dict(name=name, value=value, thr=thr, status=status, mand=mand))
        self.out("[%s] %s: %s (поріг: %s)" % (status, name, value, thr))

    def get(self, name):
        for r in self.rows:
            if r["name"] == name:
                return r
        return None

    def finish(self):
        """Додає SKIP для рядків, що не виконались (залежності не склались) або вимкнені --no-play."""
        for name in R_ORDER_ALL:
            if self.get(name) is None:
                why = "вимкнено --no-play" if (self.no_play and name in PLAY_ROWS) else "не виконано (попередній крок не пройдено)"
                mand = name not in INFO_ROWS and not (self.no_play and name in PLAY_ROWS)
                self.rows.append(dict(name=name, value=why, thr="-", status=SKIP, mand=mand))

    def bad(self):
        return [r for r in self.rows if r["mand"] and r["status"] != PASS]

    def render(self):
        rows = sorted(self.rows, key=lambda r: R_ORDER_ALL.index(r["name"]) if r["name"] in R_ORDER_ALL else 999)
        w = max(len(r["name"]) for r in rows)
        out = ["", "==== m11_list_check: підсумок ====", "%-4s | %-*s | %-44s | %s" % ("", w, "перевірка", "значення", "поріг")]
        out.append("-" * (w + 70))
        for r in rows:
            v = r["value"] if len(r["value"]) <= 44 else r["value"][:41] + "..."
            out.append("%-4s | %-*s | %-44s | %s" % (r["status"], w, r["name"], v, r["thr"]))
        n = {k: sum(1 for r in rows if r["status"] == k) for k in (PASS, FAIL, SKIP, INFO)}
        out.append("-" * (w + 70))
        out.append("PASS %d | FAIL %d | SKIP %d | INFO %d  ->  %s" % (
            n[PASS], n[FAIL], n[SKIP], n[INFO], "СПИСОК ПЕРЕВІРЕНО" if not self.bad() else "ПРОВАЛ (обовʼязкові не PASS: %d)" % len(self.bad())))
        return out


# ---------------------------------------------------------------- власний розбір кадрів LIST / FLIST / LISTID
_NUM = re.compile(r"(0|[1-9][0-9]*)\Z")
_HEX = b"0123456789ABCDEFabcdef"


def num(b):
    """Строго десяткове беззнакове число (контракт розд. 2): без «+», пробілів, провідних нулів, префіксів."""
    s = b.decode("ascii", "replace") if isinstance(b, (bytes, bytearray)) else b
    return int(s) if _NUM.match(s) else None


def unescape(b):
    """Відсоткове декодування розд. 2 -> (байти, список проблем). Проблеми: %-код без двох hex-цифр, неекрановані $ * або байт < 0x20."""
    out = bytearray()
    prob = []
    i = 0
    while i < len(b):
        c = b[i]
        if c == 0x25:
            h = b[i + 1:i + 3]
            if len(h) == 2 and all(x in _HEX for x in h):
                out.append(int(h, 16))
                i += 3
                continue
            prob.append("зламаний %-код")
        elif c in (0x24, 0x2A) or c < 0x20:
            prob.append("неекранований байт 0x%02X" % c)
        out.append(c)
        i += 1
    return bytes(out), prob


def fields(fr):
    """(ім'я, [сирі байти аргументів]) із кадру Rx: fr.raw = BODY + '*XX'."""
    parts = fr.raw[:-3].split(b",")
    return parts[0].decode("ascii", "replace"), parts[1:]


def name_issues(raw_field, limit):
    """Розбір одного текстового поля -> (імʼя bytes, [проблеми])."""
    b, prob = unescape(raw_field)
    prob = list(prob)
    if len(b) > limit:
        prob.append("довжина %d Б > %d" % (len(b), limit))
    try:
        b.decode("utf-8")
    except UnicodeDecodeError:
        prob.append("невалідний UTF-8")
    return b, prob


def parse_listid(fr):
    """LISTID,<id>,<треків>,<папок>,<обрізано> -> dict або None."""
    _, p = fields(fr)
    v = [num(x) for x in p]
    if len(p) != 4 or any(x is None for x in v) or v[0] > 65535 or v[3] not in (0, 1):
        return None
    return dict(id=v[0], tracks=v[1], folders=v[2], trunc=v[3])


def parse_list(fr):
    """LIST,<id>,<перший>,<n>,<імʼя1>…<імʼяn> -> dict(id, first, n, names=[bytes], issues=[(номер,проблема)], err=str|None)."""
    _, p = fields(fr)
    d = dict(id=None, first=None, n=None, names=[], issues=[], err=None)
    if len(p) < 3:
        d["err"] = "менше 3 аргументів"
        return d
    d["id"], d["first"], d["n"] = num(p[0]), num(p[1]), num(p[2])
    if None in (d["id"], d["first"], d["n"]):
        d["err"] = "id/перший/n не десяткові числа"
        return d
    if d["n"] < 1:
        d["err"] = "n = 0"
        return d
    if len(p) - 3 != d["n"]:
        d["err"] = "n = %d, а імен у кадрі %d" % (d["n"], len(p) - 3)
        return d
    for i, raw in enumerate(p[3:]):
        b, prob = name_issues(raw, TRACK_NAME_MAX)
        d["names"].append(b)
        d["issues"] += [(d["first"] + i, x) for x in prob]
    return d


def parse_flist(fr):
    """FLIST,<id>,<перший>,<n>,<трек1>,<кількість1>,<імʼя1>,… -> dict(…, items=[(трек, кількість, імʼя bytes)])."""
    _, p = fields(fr)
    d = dict(id=None, first=None, n=None, items=[], issues=[], err=None)
    if len(p) < 3:
        d["err"] = "менше 3 аргументів"
        return d
    d["id"], d["first"], d["n"] = num(p[0]), num(p[1]), num(p[2])
    if None in (d["id"], d["first"], d["n"]):
        d["err"] = "id/перший/n не десяткові числа"
        return d
    if d["n"] < 1:
        d["err"] = "n = 0"
        return d
    if len(p) - 3 != 3 * d["n"]:
        d["err"] = "n = %d, а полів у кадрі %d (мало бути %d)" % (d["n"], len(p) - 3, 3 * d["n"])
        return d
    for i in range(d["n"]):
        t, c = num(p[3 + 3 * i]), num(p[4 + 3 * i])
        if t is None or c is None:
            d["err"] = "запис %d: трек/кількість не числа" % (d["first"] + i)
            return d
        b, prob = name_issues(p[5 + 3 * i], FOLDER_NAME_MAX)
        d["items"].append((t, c, b))
        d["issues"] += [(d["first"] + i, x) for x in prob]
    return d


def pct(vals, q):
    """Квантиль (найближчий ранг) або None."""
    if not vals:
        return None
    s = sorted(vals)
    return s[min(len(s) - 1, max(0, int(round(q * len(s) + 0.5)) - 1))]


def ms(x):
    return "-" if x is None else "%.0f мс" % (x * 1000)


# ---------------------------------------------------------------- звʼязок із модулем
class Link:
    def __init__(self, ser, rx, out, k=1.0):
        self.ser, self.rx, self.out, self.k = ser, rx, out, k  # k — масштаб пауз (1.0 на залізі, <1 у selftest)
        self.ctx = M.Ctx(ser, rx, SimpleNamespace())
        self.logged = 0

    def drain_log(self):
        new = self.rx.since(self.logged)
        self.logged += len(new)
        for f in new:
            if f.name not in ("HB", "TIME"):
                self.out.log("<- %.3f %s" % (f.t % 10000, f.raw[:230].decode("utf-8", "replace")))

    def send(self, body):
        self.drain_log()
        self.out.log("-> %s" % body)
        M.send(self.ctx, body)
        return time.monotonic()

    def settle(self, s):
        time.sleep(s * self.k)

    def quiet(self, quiet=0.4, max_wait=3.0):
        """Чекає, поки не буде quiet с без кадрів, крім HB/TIME (META/TRACK після попередньої команди)."""
        q, mw = quiet * self.k, max_wait * self.k
        t0 = last = time.monotonic()
        n = len([f for f in self.rx.since(0) if f.name not in ("HB", "TIME")])
        while time.monotonic() - t0 < mw:
            time.sleep(0.02)
            m = len([f for f in self.rx.since(0) if f.name not in ("HB", "TIME")])
            if m != n:
                n, last = m, time.monotonic()
            elif time.monotonic() - last >= q:
                return

    def wait_hb(self, timeout):
        mark = self.rx.count()
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if len([f for f in self.rx.since(mark) if f.name == "HB"]) >= 2:
                return True
            time.sleep(0.05)
        return False

    def request(self, kind, first, cnt, parse, accepted):
        """Один запит у польоті: до 1+REQ_RETRIES спроб по REQ_TIMEOUT. Запізніла відповідь на ранішу сторінку
        (first уже прийнято раніше й ≠ запитаного) ігнорується й лічиться. -> dict(kind=page|err|lost, ...)"""
        late = 0
        for attempt in range(1 + REQ_RETRIES):
            mark = self.rx.count()
            ts = self.send("%s,%d,%d" % (kind, first, cnt))
            pos = mark
            while True:
                new = self.rx.since(pos)
                pos += len(new)
                for fr in new:
                    if fr.name == kind:
                        p = parse(fr)
                        if p["first"] is not None and p["first"] != first and p["first"] in accepted:
                            late += 1
                            continue
                        return dict(kind="page", page=p, retries=attempt, lat=fr.t - ts, late=late)
                    if fr.name == "ERR" and len(fr.args) > 1 and fr.args[1] == kind:
                        return dict(kind="err", text=fr.text(), retries=attempt, lat=fr.t - ts, late=late)
                if time.monotonic() - ts >= REQ_TIMEOUT:
                    break
                time.sleep(0.003)
        return dict(kind="lost", retries=REQ_RETRIES, lat=None, late=late)


# ---------------------------------------------------------------- кроки перевірки
def wait_list(link, src, soft, out):
    """SRC,<src> і очікування LISTID != 0 (або STATE,<src>,idle), доки приходить HB. -> dict."""
    mark = link.rx.count()
    t0 = link.send("SRC,%s" % src)
    res = dict(status=None, t_scan=None, t_list=None, listid=None, errs=[], mark=mark)
    pos = mark
    last_say = t0
    while res["status"] is None:
        new = link.rx.since(pos)
        pos += len(new)
        for fr in new:
            if fr.name == "STATE" and fr.args[:1] == [src]:
                if fr.args[1:2] == ["scan"] and res["t_scan"] is None:
                    res["t_scan"] = fr.t - t0
                elif fr.args[1:2] == ["idle"]:
                    res["status"] = "idle"
            elif fr.name == "LISTID":
                li = parse_listid(fr)
                if li and li["id"] != 0 and res["listid"] is None:
                    res["listid"], res["t_list"], res["status"] = li, fr.t - t0, "ok"
            elif fr.name == "ERR":
                res["errs"].append(fr.text())
        now = time.monotonic()
        if res["status"] is None and now - t0 > soft:
            res["status"] = "timeout"
        if res["status"] is None and now - last_say >= 5.0 * max(link.k, 0.2):
            last_say = now
            hb = [f for f in link.rx.since(mark) if f.name == "HB"]
            out("  … чекаю список: %.0f с, HB %s" % (now - t0, "іде (останній %.1f с тому)" % (now - hb[-1].t) if hb else "не видно"))
        time.sleep(0.05)
    link.settle(1.5)  # дати TRACK/FOLDER/META після LISTID дійти
    return res


def check_order(link, res):
    """LISTID != 0 має йти ПЕРЕД першим TRACK (контракт розд. 6)."""
    fr = link.rx.since(res["mark"])
    names = [f.name for f in fr if f.name in ("LISTID", "TRACK")]
    li = next((i for i, f in enumerate(fr) if f.name == "LISTID" and (parse_listid(f) or {}).get("id")), None)
    tr = next((i for i, f in enumerate(fr) if f.name == "TRACK"), None)
    if li is None:
        return False, "LISTID не знайдено"
    if tr is not None and tr < li:
        return False, "TRACK (кадр %d) раніше за LISTID (кадр %d): %s" % (tr, li, names[:4])
    return True, "LISTID раніше за TRACK" if tr is not None else "LISTID є; TRACK у вікні не видно"


def check_hello(link, a, listid, tbl):
    """HELLO,5 при активному джерелі: READY першим, порядок повного стану з LISTID, LISTID = зі скану. -> SCOPE (str) або None."""
    fr = M.cmd(link.ctx, "HELLO,5", first_wait=2.0, quiet=0.6 * link.k, max_wait=6.0)
    link.drain_log()
    if not fr:
        tbl.add(R_H1, "відповіді немає", "READY,%s,5" % a.fw, FAIL)
        return None
    r = fr[0]
    ok = r.name == "READY" and len(r.args) == 2 and r.args[0] == a.fw and r.args[1] == "5"
    tbl.add(R_H1, "перший кадр: %s" % r.text(), "READY,%s,5" % a.fw, PASS if ok else FAIL)
    order = []
    for f in fr[1:]:
        if f.name not in order:
            order.append(f.name)
    want = ["STATE", "MEDIA", "BT", "SCOPE", "AUTOSTART", "LISTID", "TRACK", "FOLDER", "META", "TIME"]
    st = fr[1].args[:2] if len(fr) > 1 and fr[1].name == "STATE" else None
    ok2 = order[:len(want)] == want[:len(order)] and len(order) >= 7 and st is not None and st[0] == a.src
    n_li = len([f for f in fr if f.name == "LISTID"])
    tbl.add(R_H2, "порядок: %s%s" % (" ".join(order), "" if n_li == 1 else " (LISTID ×%d)" % n_li),
            "STATE MEDIA BT SCOPE AUTOSTART LISTID TRACK…", PASS if ok2 and n_li == 1 else FAIL)
    li = next((parse_listid(f) for f in fr if f.name == "LISTID"), None)
    ok3 = li is not None and li == listid
    tbl.add(R_H3, "HELLO: %s; скан: %s" % (
        "-" if li is None else "id=%d,%d,%d,%d" % (li["id"], li["tracks"], li["folders"], li["trunc"]),
        "id=%d,%d,%d,%d" % (listid["id"], listid["tracks"], listid["folders"], listid["trunc"])), "збігаються", PASS if ok3 else FAIL)
    sc = next((f.args[0] for f in fr if f.name == "SCOPE" and f.args), None)
    return sc


def load_list(link, lid, total, tbl):
    """LIST сторінками; рядки таблиці R_L_*. -> (tracks{номер: bytes}, статистика)."""
    S = dict(tracks={}, starts=set(), pages=0, lost=0, retries=0, lat=[], dup=0, late=0, shape=None, errtxt=None,
             idbad=[], names=[], extra=0)
    nxt = 1
    guard = stuck = 0
    while nxt <= total and guard < total + 8:
        guard += 1
        r = link.request("LIST", nxt, LIST_PAGE, parse_list, S["starts"])
        S["retries"] += r["retries"]
        S["late"] += r["late"]
        if r["kind"] == "lost":
            S["lost"] += 1
            break
        if r["kind"] == "err":
            S["errtxt"] = "перший=%d: %s" % (nxt, r["text"])
            break
        p = r["page"]
        S["pages"] += 1
        S["lat"].append(r["lat"])
        if p["err"]:
            S["shape"] = "перший=%d: %s" % (nxt, p["err"])
            break
        if p["id"] != lid:
            S["idbad"].append("перший=%d: id %d ≠ %d" % (p["first"], p["id"], lid))
        S["names"] += [(n, x) for n, x in p["issues"]]
        S["starts"].add(p["first"])
        for i, b in enumerate(p["names"]):
            k = p["first"] + i
            if k in S["tracks"]:
                S["dup"] += 1
            else:
                S["tracks"][k] = b
            if k > total:
                S["extra"] += 1
        new_next = p["first"] + p["n"]
        if new_next > nxt:
            nxt = new_next
            stuck = 0
        else:  # сторінка не просунула курсор (дубль): повторюємо запит, але не більше двох разів поспіль
            stuck += 1
            if stuck >= 2:
                break
    tr = S["tracks"]
    missing = [k for k in range(1, total + 1) if k not in tr]
    ok_pages = not S["lost"] and not S["shape"] and not S["errtxt"]
    detail = "%d стор., втрачено %d" % (S["pages"], S["lost"])
    if S["shape"] or S["errtxt"]:
        detail += "; " + (S["shape"] or S["errtxt"])
    tbl.add(R_L_PAGES, detail, "0 втрат, кадри коректні", PASS if ok_pages else FAIL)
    tbl.add(R_L_HOLE, "відсутні номери: %d%s" % (len(missing), (" (напр. %s)" % missing[:5]) if missing else ""), "0",
            PASS if not missing else FAIL)
    tbl.add(R_L_DUP, "дублікатів: %d" % S["dup"], "0", PASS if not S["dup"] else FAIL)
    sm = len(tr)
    tbl.add(R_L_SUM, "%d з %d%s" % (sm, total, ", поза списком: %d" % S["extra"] if S["extra"] else ""), "= %d" % total,
            PASS if sm == total and not S["extra"] else FAIL)
    tbl.add(R_L_NAMES, "порушень: %d%s" % (len(S["names"]), (" (напр. №%d: %s)" % S["names"][0]) if S["names"] else ""), "0",
            PASS if not S["names"] else FAIL)
    tbl.add(R_L_ID, "чужих id: %d%s" % (len(S["idbad"]), (" (%s)" % S["idbad"][0]) if S["idbad"] else ""), "0 (= %d)" % lid,
            PASS if not S["idbad"] else FAIL)
    return tr, S


def load_flist(link, lid, total, nfold, tbl):
    """FLIST сторінками; рядки R_F_*. -> (folders[(трек, кількість, імʼя)], статистика)."""
    S = dict(items=[], starts=set(), pages=0, lost=0, retries=0, lat=[], shape=None, errtxt=None, idbad=[], names=[], late=0)
    nxt = 1
    guard = 0
    while nxt <= max(nfold, 1) and guard < nfold + 8:
        guard += 1
        r = link.request("FLIST", nxt, FLIST_PAGE, parse_flist, S["starts"])
        S["retries"] += r["retries"]
        S["late"] += r["late"]
        if r["kind"] == "lost":
            S["lost"] += 1
            break
        if r["kind"] == "err":
            S["errtxt"] = "перший=%d: %s" % (nxt, r["text"])
            break
        p = r["page"]
        S["pages"] += 1
        S["lat"].append(r["lat"])
        if p["err"]:
            S["shape"] = "перший=%d: %s" % (nxt, p["err"])
            break
        if p["id"] != lid:
            S["idbad"].append("перший=%d: id %d ≠ %d" % (p["first"], p["id"], lid))
        S["names"] += p["issues"]
        S["starts"].add(p["first"])
        if p["first"] != nxt:
            S["shape"] = "очікувався перший=%d, прийшов %d" % (nxt, p["first"])
            break
        S["items"] += p["items"]
        nxt = p["first"] + p["n"]
    it = S["items"]
    ok_pages = not S["lost"] and not S["shape"] and not S["errtxt"]
    detail = "%d стор., втрачено %d, записів %d" % (S["pages"], S["lost"], len(it))
    if S["shape"] or S["errtxt"]:
        detail += "; " + (S["shape"] or S["errtxt"])
    tbl.add(R_F_PAGES, detail, "0 втрат, кадри коректні", PASS if ok_pages else FAIL)
    probs = []
    if not it:
        probs.append("записів немає")
    else:
        if it[0][0] != 1:
            probs.append("перша починається з %d, а не з 1" % it[0][0])
        for i in range(1, len(it)):
            want = it[i - 1][0] + it[i - 1][1]
            if it[i][0] != want:
                probs.append("папка %d: початок %d, очікувався %d (%s)" % (i + 1, it[i][0], want, "перекриття" if it[i][0] < want else "дірка"))
        for i, (t, c, _) in enumerate(it):
            if c < 1:
                probs.append("папка %d: кількість %d < 1" % (i + 1, c))
    tbl.add(R_F_RANGE, "порушень: %d%s" % (len(probs), (" (%s)" % probs[0]) if probs else ""), "0", PASS if not probs else FAIL)
    sm = sum(c for _, c, _ in it)
    tbl.add(R_F_SUM, "Σ = %d, треків = %d" % (sm, total), "Σ = %d" % total, PASS if sm == total else FAIL)
    tbl.add(R_F_COUNT, "записів %d, LISTID.папок = %d" % (len(it), nfold), "= %d" % nfold, PASS if len(it) == nfold else FAIL)
    tbl.add(R_F_NAMES, "порушень: %d%s" % (len(S["names"]), (" (папка %d: %s)" % S["names"][0]) if S["names"] else ""), "0",
            PASS if not S["names"] else FAIL)
    tbl.add(R_F_ID, "чужих id: %d%s" % (len(S["idbad"]), (" (%s)" % S["idbad"][0]) if S["idbad"] else ""), "0 (= %d)" % lid,
            PASS if not S["idbad"] else FAIL)
    folders = [(t, c, b) for t, c, b in it]
    return folders, S


def folder_of(folders, n):
    for t, c, b in folders:
        if t <= n < t + c:
            return t, c, b
    return None


def pick_samples(folders, total, k, seed):
    """Перший і останній трек кожної папки + k випадкових (seed); порядок перемішано (стрибки між папками), без повторів."""
    rnd = random.Random(seed)
    s = []
    for t, c, _ in folders:
        s += [t, t + c - 1]
    s += rnd.sample(range(1, total + 1), min(k, total))
    seen, out = set(), []
    for n in s:
        if n not in seen and 1 <= n <= total:
            seen.add(n)
            out.append(n)
    rnd.shuffle(out)
    return out


def gather_play(link, mark, src, timeout):
    """Чекає STATE,<src>,* (останній кадр старту треку) або ERR, потім ще трохи (META/TIME). -> не-HB кадри."""
    end = time.monotonic() + timeout
    stop_at = None
    while time.monotonic() < end:
        fr = M.non_hb(link.rx.since(mark))
        if stop_at is None and any((f.name == "STATE" and f.args[:1] == [src]) or f.name == "ERR" for f in fr):
            stop_at = time.monotonic() + 0.35 * link.k
        if stop_at is not None and time.monotonic() >= stop_at:
            break
        time.sleep(0.01)
    return M.non_hb(link.rx.since(mark))


def play_samples(link, a, lid, total, folders, scope, tbl, out):
    """PLAYFILE,<n>,<id> по вибірці; повтор того ж n. -> список затримок старту."""
    src = a.src
    samples = pick_samples(folders, total, a.samples, a.seed)
    out("  вибірка PLAYFILE (%d): %s" % (len(samples), samples))
    # підготовка: відомий поточний трек (після SRC модуль відновлює збережений, n = поточний не дав би TRACK)
    cur = None
    for n0 in (1, 2) if total >= 2 else (1,):
        link.quiet()
        mark = link.rx.count()
        link.send("PLAYFILE,%d,%d" % (n0, lid))
        fr = gather_play(link, mark, src, 5.0)
        if any(f.name == "TRACK" for f in fr):
            cur = n0
            break
    link.quiet()
    bad_t, bad_f, bad_r, lats, skipped = [], [], [], [], 0
    repeat_at = {0, len(samples) // 2, len(samples) - 1}
    done = 0
    for idx, n in enumerate(samples):
        if n == cur:
            skipped += 1
            continue
        link.quiet()
        mark = link.rx.count()
        ts = link.send("PLAYFILE,%d,%d" % (n, lid))
        fr = gather_play(link, mark, src, 5.0)
        done += 1
        tf = folder_of(folders, n)
        want_t = [str(n), str(total)] if scope != "1" else [str(n - tf[0] + 1), str(tf[1])]
        trs = [f for f in fr if f.name == "TRACK"]
        fos = [f for f in fr if f.name == "FOLDER"]
        errs = [f for f in fr if f.name == "ERR"]
        if errs:
            bad_t.append("n=%d: %s" % (n, errs[0].text()))
            bad_f.append("n=%d: ERR" % n)
        else:
            if not trs:
                bad_t.append("n=%d: TRACK немає за 5 с (%s)" % (n, M.fmt(fr[:4])))
            else:
                lats.append(trs[0].t - ts)
                if trs[0].args[:2] != want_t:
                    bad_t.append("n=%d: TRACK,%s, очікувалось %s (SCOPE=%s)" % (n, ",".join(trs[0].args[:2]), ",".join(want_t), scope))
            if not fos:
                bad_f.append("n=%d: FOLDER немає" % n)
            else:
                got_name, got_cnt = fos[0].args[0].encode("utf-8"), fos[0].args[1] if len(fos[0].args) > 1 else None
                if fos[0].args[0].encode("utf-8") != tf[2] or got_cnt != str(tf[1]):
                    bad_f.append("n=%d: FOLDER,%s,%s ≠ FLIST %s,%d" % (n, fos[0].args[0], got_cnt, tf[2].decode("utf-8", "replace"), tf[1]))
        cur = n
        if idx in repeat_at:  # той самий n ще раз: перезапуск без TRACK/FOLDER/META
            link.quiet(0.6, 3.0)
            mark2 = link.rx.count()
            link.send("PLAYFILE,%d,%d" % (n, lid))
            time.sleep(1.2 * link.k)
            fr2 = M.non_hb(link.rx.since(mark2))
            bad = [f.text() for f in fr2 if f.name in ("TRACK", "FOLDER", "META", "ERR")]
            if bad:
                bad_r.append("n=%d: %s" % (n, " | ".join(bad[:3])))
            out("  повтор n=%d -> %s" % (n, M.fmt(fr2)))
    note = ", пропущено (поточний) %d" % skipped if skipped else ""
    tbl.add(R_P_TRACK, "%d із %d без збоїв%s%s" % (done - len(bad_t), done, note, (" [%s]" % bad_t[0]) if bad_t else ""),
            "усі (SCOPE=%s: %s)" % (scope, "глобальний № / всього" if scope != "1" else "№ у папці / кількість у папці"), PASS if not bad_t and done else FAIL)
    tbl.add(R_P_FOLDER, "%d із %d збігів імені й кількості%s" % (done - len(bad_f), done, (" [%s]" % bad_f[0]) if bad_f else ""),
            "усі", PASS if not bad_f and done else FAIL)
    tbl.add(R_P_REPEAT, "повторів %d, порушень %d%s" % (len(repeat_at), len(bad_r), (" [%s]" % bad_r[0]) if bad_r else ""),
            "0", PASS if not bad_r else FAIL)
    return lats


def expect_one_err(link, body, code, detail):
    """Команда -> рівно один ERR,<code>,<detail> (TIME ігноруємо). -> (ok, опис)."""
    mark = link.rx.count()
    link.send(body)
    time.sleep(0.9 * link.k)
    fr = [f for f in M.non_hb(link.rx.since(mark)) if f.name != "TIME"]
    ok = len(fr) == 1 and fr[0].name == "ERR" and fr[0].args[:2] == [code, detail]
    return ok, M.fmt(fr)


def error_checks(link, a, lid, total, tbl):
    ok, d = expect_one_err(link, "LIST,%d,1" % (total + 1), "bad_arg", "LIST")
    tbl.add(R_E_LIST, "LIST,%d,1 -> %s" % (total + 1, d), "ERR,bad_arg,LIST", PASS if ok else FAIL)
    if a.no_play:
        return
    ok, d = expect_one_err(link, "PLAYFILE,0", "bad_arg", "PLAYFILE")
    tbl.add(R_E_PF0, "PLAYFILE,0 -> %s" % d, "ERR,bad_arg,PLAYFILE", PASS if ok else FAIL)
    foreign = lid % 65535 + 1  # ≠ lid, у межах 1..65535
    ok1, d1 = expect_one_err(link, "PLAYFILE,1,%d" % foreign, "stale_list", "PLAYFILE")
    ok2, d2 = expect_one_err(link, "PLAYFILE,1,0", "stale_list", "PLAYFILE")
    tbl.add(R_E_STALE, "id=%d -> %s; id=0 -> %s" % (foreign, d1, d2), "ERR,stale_list,PLAYFILE (обидва)", PASS if ok1 and ok2 else FAIL)


def run_suite(link, a, tbl, out):
    """Увесь прогін на вже відкритому звʼязку. -> код виходу 0/1/2."""
    rx = link.rx
    if not link.wait_hb(6.0):
        tbl.add(R_HB, "HB не видно за 6 с", "≥2 HB", FAIL)
        return 2
    tbl.add(R_HB, "HB іде (seq %s)" % [f.args[0] for f in rx.since(0) if f.name == "HB"][-1], "≥2 HB за 6 с", PASS)
    bad0 = rx.bad
    run_t0 = time.monotonic()
    link.send("SRC,off")
    link.settle(1.5)
    res = wait_list(link, a.src, a.list_timeout, out)
    if res["status"] != "ok":
        why = {"idle": "STATE,%s,idle: носія/треків немає %s" % (a.src, res["errs"][:2]),
               "timeout": "за %.0f с LISTID не прийшов (HB %s)" % (a.list_timeout, "є" if any(f.name == "HB" for f in rx.since(res["mark"])) else "немає")}[res["status"]]
        tbl.add(R_READY, why, "LISTID != 0 за ≤ %.0f с" % a.list_timeout, FAIL)
        return 1
    li = res["listid"]
    tbl.add(R_READY, "LISTID,%d,%d,%d,%d через %.1f с" % (li["id"], li["tracks"], li["folders"], li["trunc"], res["t_list"]),
            "≤ %.0f с (мʼякий)" % a.list_timeout, PASS)
    tbl.add(R_I_SCAN, "STATE,%s,scan через %s; LISTID через %.1f с" % (a.src, "-" if res["t_scan"] is None else "%.2f с" % res["t_scan"], res["t_list"]), "інфо", INFO)
    ok, d = check_order(link, res)
    tbl.add(R_ORDER, d, "LISTID раніше TRACK", PASS if ok else FAIL)
    tbl.add(R_I_TRUNC, "%d%s" % (li["trunc"], " (скан зупинено too_many_files: список — префікс)" if li["trunc"] else ""), "інфо", INFO)
    if li["tracks"] < 1 or li["folders"] < 1:
        tbl.add(R_L_PAGES, "LISTID: треків=%d, папок=%d" % (li["tracks"], li["folders"]), "треків ≥ 1, папок ≥ 1", FAIL)
        return 1
    scope = check_hello(link, a, li, tbl)
    if scope is None:
        scope = "0"
        out("  SCOPE із повного стану не видно, вважаю 0")
    link.quiet()
    # завантаження списку
    t_load0 = time.monotonic()
    tracks, LS = load_list(link, li["id"], li["tracks"], tbl)
    t_list = time.monotonic() - t_load0
    t_f0 = time.monotonic()
    folders, FS = load_flist(link, li["id"], li["tracks"], li["folders"], tbl)
    t_flist = time.monotonic() - t_f0
    lat = LS["lat"] + FS["lat"]
    tbl.add(R_I_TIME, "LIST %.2f с (%d стор.) + FLIST %.2f с (%d стор.) = %.2f с" % (t_list, LS["pages"], t_flist, FS["pages"], t_list + t_flist), "інфо", INFO)
    tbl.add(R_I_LAT, "p50 %s, p95 %s, макс %s" % (ms(pct(lat, 0.5)), ms(pct(lat, 0.95)), ms(max(lat) if lat else None)), "інфо (таймаут 500 мс)", INFO)
    tbl.add(R_I_RETRY, "повторів %d, втрачених сторінок %d, запізнілих дублікатів ігноровано %d" % (
        LS["retries"] + FS["retries"], LS["lost"] + FS["lost"], LS["late"] + FS["late"]), "інфо (≤2 повтори на запит)", INFO)
    # PLAYFILE і помилки
    lats = []
    can_nav = bool(folders) and LS["tracks"] and not (LS["lost"] or FS["lost"])
    if not a.no_play:
        if can_nav and sum(c for _, c, _ in folders) == li["tracks"]:
            lats = play_samples(link, a, li["id"], li["tracks"], folders, scope, tbl, out)
        else:
            out("  PLAYFILE пропущено: список/FLIST не завантажено цілком (немає з чим звіряти)")
    if lats:
        tbl.add(R_I_START, "p50 %s, p95 %s, макс %s (USB до 1,25 с — не помилка)" % (ms(pct(lats, 0.5)), ms(pct(lats, 0.95)), ms(max(lats))), "інфо", INFO)
    error_checks(link, a, li["id"], li["tracks"], tbl)
    # LISTID протягом прогону
    ids = [parse_listid(f) for f in rx.since(res["mark"]) if f.name == "LISTID"]
    changed = [x for x in ids[1:] if x is None or x["id"] != li["id"]]
    ids_hello = len(ids)
    tbl.add(R_I_STABLE, "LISTID,%d без змін (кадрів LISTID: %d)" % (li["id"], ids_hello) if not changed else
            "ЗМІНИВСЯ: %s" % [x and x["id"] for x in changed[:3]], "інфо (список не має скидатись)", INFO)
    # кадри
    bad = rx.bad - bad0
    mx = rx.max_len
    tbl.add(R_XOR, "биті/завеликі кадри за прогін: %d; макс. довжина кадру %d Б" % (bad, mx), "0; ≤255 Б", PASS if bad == 0 and mx <= 255 else FAIL)
    hb = [f for f in rx.since(0) if f.name == "HB" and f.t >= run_t0]
    gaps = [(b.t - a_.t) for a_, b in zip(hb, hb[1:]) if b.t - a_.t > HB_GAP]
    tbl.add(R_I_HB, "розривів %d%s" % (len(gaps), (", макс. %.1f с (відомий ризик: ST-Link VCP на 921600 губить кадри)" % max(gaps)) if gaps else ""),
            "інфо, не FAIL", INFO)
    return 0


def run(args, ser, out, k=1.0):
    """Відкритий порт/імітація -> (код виходу, таблиця)."""
    rx = M.Rx(ser)
    rx.start()
    link = Link(ser, rx, out, k)
    tbl = Table(out, args.no_play)
    t0 = time.monotonic()
    code = 1
    try:
        code = run_suite(link, args, tbl, out)
    except KeyboardInterrupt:
        out("Перервано користувачем.")
        code = 1
    except Exception as e:  # noqa: BLE001
        out("ВИНЯТОК: %r" % e)
        code = 1
    finally:
        try:
            link.send("SRC,off")
            time.sleep(0.3 * k)
        except Exception:  # noqa: BLE001
            pass
        link.drain_log()
        rx.stop_flag = True
        rx.join(1.0)
    tbl.finish()
    for s in tbl.render():
        out(s)
    out("Тривалість %.0f с; кадрів від модуля: %d, биті: %d; лог: %s" % (time.monotonic() - t0, rx.count(), rx.bad, out.path))
    if code == 2:
        return 2, tbl
    return (1 if tbl.bad() else 0), tbl


# ---------------------------------------------------------------- імітований модуль (--selftest)
class FakeSerial:
    """Мінімальний замінник pyserial: read(n) із таймаутом 50 мс, write/flush/close."""

    def __init__(self):
        self._rx, self._tx = bytearray(), bytearray()
        self._lock = threading.Lock()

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

    def write(self, data):
        with self._lock:
            self._tx += data

    def flush(self):
        pass

    def close(self):
        pass

    def dev_put(self, data):
        with self._lock:
            self._rx += data

    def dev_take(self):
        with self._lock:
            out = bytes(self._tx)
            self._tx.clear()
        return out


def esc(b):
    """Екранування розд. 2: % , * $ і байти < 0x20."""
    o = bytearray()
    for c in b:
        if c in (0x25, 0x2C, 0x2A, 0x24) or c < 0x20:
            o += b"%%%02X" % c
        else:
            o.append(c)
    return bytes(o)


def make_dataset():
    """1235 треків, 9 папок (Σ = 12+40+120+160+200+250+150+200+103), кирилиця, коми, %, імʼя на межі 96 Б."""
    counts = [12, 40, 120, 160, 200, 250, 150, 200, 103]
    fnames = ["/", "Rock", "Привіт", "Jazz, Blues", "100% Hits", "Фольк", "Ambient", "Metal", "Pop"]
    names = []
    for i in range(1, sum(counts) + 1):
        if i == 7:
            n = "Я" * 48                      # рівно 96 Б (2 Б на літеру)
        elif i == 99:
            n = "x" * 96                      # рівно 96 Б ASCII
        elif i == 150:
            n = "Ж" * 47 + "ab"             # 96 Б, межа символу
        elif i % 37 == 0:
            n = "Пісня, з комою №%d" % i
        elif i % 53 == 0:
            n = "Знижка 100% %2C тест " + str(i)  # буквальний %2C в імені: має прийти як %252C
        else:
            n = ("Трек %04d" % i) if i % 2 else ("Track %04d" % i)
        names.append(n.encode("utf-8"))
    folders, t = [], 1
    for c, fn in zip(counts, fnames):
        folders.append((t, c, fn.encode("utf-8")))
        t += c
    return names, folders


class FakeModule(threading.Thread):
    """Імітує модуль за контрактом v5 (LIST, FLIST, LISTID, PLAYFILE, HELLO/GET, SRC). fault — навмисний збій:
    hole | dup | sum | xor | foreign_id (рівно п'ять збоїв із завдання M11d)."""

    def __init__(self, ser, fault=None, scope="0", hb=0.25, scan_delay=0.4, fw=M.FW_VERSION):
        super().__init__(daemon=True)
        self.ser, self.fault, self.scope, self.hb, self.scan_delay, self.fw = ser, fault, scope, hb, scan_delay, fw
        self.names, self.folders = make_dataset()
        self.total = len(self.names)
        self.src, self.state, self.lid, self.next_id, self.cur = "off", "idle", 0, 41, 0
        self.shuf, self.rep = "0", "0"
        self.buf, self.pending, self.seq, self.stop_flag, self.nreq = b"", [], 0, False, 0

    # --- кадри
    def emit(self, body):
        if isinstance(body, str):
            body = body.encode("utf-8")
        self.ser.dev_put(M.make_frame(body))

    def emit_bad_xor(self, body):
        self.ser.dev_put(b"$" + body + b"*%02X\n" % ((M.xor_sum(body) + 1) & 0xFF))

    def folder_of(self, n):
        for t, c, b in self.folders:
            if t <= n < t + c:
                return t, c, b

    def track_frames(self, n):
        t, c, b = self.folder_of(n)
        num, tot = (n, self.total) if self.scope == "0" else (n - t + 1, c)
        return [b"TRACK,%d,%d" % (num, tot), b"FOLDER," + esc(b) + b",%d" % c, b"META,Artist,%s,Album" % esc(self.names[n - 1]),
                b"TIME,0,200"]

    def listid_frame(self):
        if not self.lid:
            return b"LISTID,0,0,0,0"
        return b"LISTID,%d,%d,%d,0" % (self.lid, self.total, len(self.folders))

    def full_state(self):
        fr = [("STATE,%s,%s,%s,%s" % (self.src, self.state, self.shuf, self.rep)).encode(), b"MEDIA,1,1", b"BT,disconnected,",
              b"SCOPE," + self.scope.encode(), b"AUTOSTART,1", self.listid_frame()]
        if self.src in ("sd", "usb") and self.state in ("play", "pause", "stop") and self.cur:
            fr += self.track_frames(self.cur)
        return fr

    def err(self, code, det):
        self.emit("ERR,%s,%s" % (code, det))

    # --- LIST / FLIST
    def list_body(self, first, cnt, id_, req_first):
        names, i = [], first
        while i <= min(self.total, first + cnt - 1):
            cand = esc(self.names[i - 1])
            hdr = b"LIST,%d,%d,%d" % (id_, first, len(names) + 1)
            if len(hdr + b"".join(b"," + x for x in names + [cand])) > 250:
                break
            names.append(cand)
            i += 1
        return b"LIST,%d,%d,%d" % (id_, first, len(names)) + b"".join(b"," + x for x in names)

    def flist_body(self, first, cnt):
        parts, n = [], 0
        for k in range(first - 1, min(len(self.folders), first - 1 + cnt)):
            t, c, b = self.folders[k]
            if self.fault == "sum" and k == len(self.folders) - 1:
                c -= 1  # Σ кількостей на 1 менше за треків
            rec = b",%d,%d," % (t, c) + esc(b)
            if len(b"FLIST,%d,%d,%d" % (self.lid, first, n + 1) + b"".join(parts) + rec) > 250:
                break
            parts.append(rec)
            n += 1
        return b"FLIST,%d,%d,%d" % (self.lid, first, n) + b"".join(parts)

    @staticmethod
    def dec(a):
        return int(a) if re.match(r"(0|[1-9][0-9]*)\Z", a) else None

    def state_gate(self, name):
        """Стан (розд. 4): scan -> bad_state; src off/bt -> bad_state; sd/usb idle -> no_media. True, якщо відхилено."""
        if self.src in ("off", "bt") or self.state == "scan":
            self.err("bad_state", name)
            return True
        if self.state == "idle":
            self.err("no_media", name)
            return True
        return False

    def handle(self, body):
        parts = body.decode("utf-8").split(",")
        name, a = parts[0], parts[1:]
        if name == "HELLO":
            v = self.dec(a[0]) if a else None
            if v is None:
                return self.err("bad_arg", "HELLO")
            self.emit("READY,%s,5" % self.fw)
            if v == 5:
                for f in self.full_state():
                    self.emit(f)
        elif name == "GET":
            for f in self.full_state():
                self.emit(f)
        elif name == "SRC":
            self.set_src(a[0] if a else "")
        elif name in ("LIST", "FLIST"):
            v = [self.dec(x) for x in a]
            if len(a) != 2 or None in v or v[0] < 1 or not 1 <= v[1] <= 32:
                return self.err("bad_arg", name)
            if self.state_gate(name):
                return
            if v[0] > (self.total if name == "LIST" else len(self.folders)):
                return self.err("bad_arg", name)
            if name == "FLIST":
                return self.emit(self.flist_body(v[0], v[1]))
            first, id_ = v[0], self.lid
            self.nreq += 1                      # збої прив'язані до порядкового номера запиту LIST (сторінки не мають фіксованих меж)
            if self.fault == "hole" and self.nreq == 3:
                first = v[0] + 1                # модуль «губить» перший трек запитаної сторінки
            elif self.fault == "dup" and self.nreq == 3:
                first = v[0] - 1                # перекриття: останній трек попередньої сторінки віддається вдруге
            elif self.fault == "foreign_id" and self.nreq == 4:
                id_ = self.lid + 1              # сторінка з чужим id
            body_ = self.list_body(first, v[1], id_, v[0])
            if self.fault == "xor" and self.nreq == 2:
                return self.emit_bad_xor(body_)  # перша спроба — з хибною сумою (повтор піде валідний)
            self.emit(body_)
        elif name == "PLAYFILE":
            v = [self.dec(x) for x in a]
            if not 1 <= len(a) <= 2 or None in v or v[0] < 1:
                return self.err("bad_arg", name)
            if self.state_gate(name):
                return
            if len(a) == 2 and v[1] != self.lid:
                return self.err("stale_list", name)
            if v[0] > self.total:
                return self.err("bad_arg", name)
            time.sleep(0.02)
            if v[0] == self.cur:
                self.emit(b"TIME,0,200")
                return
            self.cur = v[0]
            for f in self.track_frames(self.cur):
                self.emit(f)
            self.state = "play"
            self.emit("STATE,%s,play,%s,%s" % (self.src, self.shuf, self.rep))

    def set_src(self, want):
        if want == self.src:
            return
        if self.lid:
            self.lid = 0
            self.emit(self.listid_frame())
        self.cur = 0
        if want in ("sd", "usb"):
            self.src, self.state = want, "scan"
            self.emit("STATE,%s,scan,%s,%s" % (want, self.shuf, self.rep))
            self.pending.append(time.monotonic() + self.scan_delay)
        else:
            self.src, self.state = want, "idle"
            self.emit("STATE,%s,idle,%s,%s" % (want, self.shuf, self.rep))

    def run(self):
        last_hb = 0.0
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
                            self.handle(body)
            for t in list(self.pending):
                if now >= t:
                    self.pending.remove(t)
                    if self.src in ("sd", "usb") and self.state == "scan":
                        self.lid = self.next_id
                        self.next_id += 1
                        self.cur = 7                      # «відновлений» трек
                        self.state = "play"
                        self.emit(self.listid_frame())    # LISTID ПЕРЕД TRACK
                        for f in self.track_frames(self.cur):
                            self.emit(f)
                        self.emit("STATE,%s,play,%s,%s" % (self.src, self.shuf, self.rep))
            if now - last_hb >= self.hb:
                last_hb = now
                self.emit("HB,%d" % self.seq)
                self.seq = (self.seq + 1) % 65536
            time.sleep(0.003)


def selftest(out):
    """Імітований модуль: позитивні прогони (sd/SCOPE 0, usb/SCOPE 1, --no-play) і п'ять навмисних збоїв."""
    bad = 0

    def chk(title, ok, extra=""):
        nonlocal bad
        bad += not ok
        out("[%s] %s %s" % ("ok" if ok else "НЕВІРНО", title, extra))

    def one(title, fault=None, src="sd", scope="0", no_play=False, show=False):
        out("")
        out("=" * 8 + " selftest: %s " % title + "=" * 8)
        ser = FakeSerial()
        dev = FakeModule(ser, fault=fault, scope=scope)
        dev.start()
        args = SimpleNamespace(src=src, samples=12, seed=1, no_play=no_play, fw=M.FW_VERSION, list_timeout=20.0)
        code, tbl = run(args, ser, out, k=0.25)
        dev.stop_flag = True
        dev.join(1.0)
        return code, tbl

    ds_names, ds_folders = make_dataset()
    chk("набір імітації: ≥1200 треків, 9 папок, кирилиця/кома/% /межа 96 Б",
        len(ds_names) >= 1200 and len(ds_folders) == 9 and max(len(n) for n in ds_names) == 96
        and any(b"," in n for n in ds_names) and any(b"%" in n for n in ds_names) and any(ord(c) > 127 for n in ds_names for c in n.decode()))
    code, tbl = one("позитивний: sd, SCOPE=0", src="sd", scope="0")
    mand = [r for r in tbl.rows if r["mand"]]
    chk("sd/SCOPE=0: усі обовʼязкові PASS, код 0", code == 0 and all(r["status"] == PASS for r in mand), "код=%d, обовʼязкових %d" % (code, len(mand)))
    code, tbl = one("позитивний: usb, SCOPE=1", src="usb", scope="1")
    chk("usb/SCOPE=1: усі обовʼязкові PASS, код 0", code == 0 and all(r["status"] == PASS for r in tbl.rows if r["mand"]), "код=%d" % code)
    code, tbl = one("позитивний: --no-play", src="sd", no_play=True)
    chk("--no-play: PLAYFILE-рядки SKIP, решта PASS, код 0",
        code == 0 and all(tbl.get(n)["status"] == SKIP for n in PLAY_ROWS) and all(r["status"] == PASS for r in tbl.rows if r["mand"]), "код=%d" % code)
    faults = [("hole", R_L_HOLE, "дірка між сторінками"), ("dup", R_L_DUP, "дублікат"), ("sum", R_F_SUM, "Σ ≠ треків (FLIST)"),
              ("xor", R_XOR, "хибний XOR"), ("foreign_id", R_L_ID, "сторінка з чужим id")]
    for fault, row, title in faults:
        code, tbl = one("збій: %s" % title, fault=fault, src="sd")
        r = tbl.get(row)
        others = [x["name"] for x in tbl.rows if x["mand"] and x["status"] != PASS and x["name"] != row]
        chk("збій «%s» -> FAIL у рядку «%s»" % (title, row), r is not None and r["status"] == FAIL and code == 1,
            "значення: %s; код=%d; інші не-PASS: %s" % (r and r["value"], code, others or "немає"))
    out("")
    out("САМОТЕСТ: %s" % ("УСПІХ" if not bad else "ПРОВАЛ (%d)" % bad))
    return 1 if bad else 0


# ---------------------------------------------------------------- main
def main(argv=None):
    ap = argparse.ArgumentParser(description="M11d: перевірка списку файлів (LIST/FLIST/LISTID/PLAYFILE, proto_ver=5) на залізі по UART1")
    ap.add_argument("port", nargs="?", help="COM-порт USB-UART адаптера на UART1 модуля, напр. COM7")
    ap.add_argument("--baud", type=int, default=921600)
    ap.add_argument("--src", choices=("sd", "usb"), help="яке джерело перевіряти (обовʼязково без --selftest)")
    ap.add_argument("--samples", type=int, default=12, help="скільки випадкових треків додати до першого/останнього кожної папки (за замовч. 12)")
    ap.add_argument("--seed", type=int, default=1, help="зерно вибірки (за замовч. 1)")
    ap.add_argument("--no-play", action="store_true", help="без PLAYFILE (рядки г і д для PLAYFILE дають SKIP, у код виходу не входять)")
    ap.add_argument("--fw", default=M.FW_VERSION, help="очікувана версія прошивки в READY (за замовч. %s)" % M.FW_VERSION)
    ap.add_argument("--list-timeout", type=float, default=60.0, help="мʼякий ліміт очікування LISTID після SRC, с (за замовч. 60)")
    ap.add_argument("--selftest", action="store_true", help="самотест на імітованому модулі (без порту)")
    args = ap.parse_args(argv)
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:  # noqa: BLE001
        pass
    out = Out(new_log_path())
    try:
        if args.selftest:
            return selftest(out)
        if not args.port or not args.src:
            ap.error("потрібні COM-порт і --src sd|usb (або --selftest)")
        if M.serial is None:
            out("Потрібен pyserial:  pip install pyserial")
            return 2
        try:
            ser = M.serial.Serial(args.port, args.baud, timeout=0.05, write_timeout=2)
        except Exception as e:  # noqa: BLE001
            out("Не вдалось відкрити %s: %s" % (args.port, e))
            return 2
        out("m11_list_check: порт %s, %d, src=%s, samples=%d, seed=%d, no_play=%s, fw=%s" % (
            args.port, args.baud, args.src, args.samples, args.seed, args.no_play, args.fw))
        try:
            code, _ = run(args, ser, out)
        finally:
            ser.close()
        return code
    finally:
        out.close()


if __name__ == "__main__":
    sys.exit(main())
