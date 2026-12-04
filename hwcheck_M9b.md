# hwcheck M9b: перевірка на залізі

Підстав свої порти (`COMx` — адаптер UART1, `COMy` — штатний USB плати/UART0). S3 відʼєднано від GPIO32/33, монітор порту закрито. Флешка: та сама велика (FAT32, 16 ГБ, 1 235 mp3), телефон спарений і сам перепідключається. Усе нижче я **не запускав**: це перший запуск на залізі.

## 0. Збірки і тести (на ПК)
1. Що зробити: native-тести.
   Команда: `pio test -e native`
   Очікується: усі тести зелені, серед них нові `test_app_where` (6), `test_scan_cache_policy` (6), `test_cache_resize_peak` (4).
   Надіслати: хвіст виводу (рядок підсумку) і назви тестів, що впали (якщо є).
2. Що зробити: усі збірки.
   Команда: `pio run -e esp32dev -e esp32dev_test -e esp32dev_usb -e esp32dev_usb_longplay -e esp32dev_release -e esp32dev_usb_release -e esp32dev_usb_release_uda`
   Очікується: 0 попереджень, 0 помилок; статична RAM не більше ніж M9 плюс 512 Б; різниця Flash до M9 — у таблиці звіту (приріст понад 4 КБ у релізах і понад 10 КБ у діагностичних треба пояснити).
   Надіслати: для кожного env рядки `RAM:` і `Flash:` та будь-які `warning:`.
3. Що зробити: перевірити, що контракт не зламано.
   Команда: `python tools/m5c4_frames.py COM7 --usb-expected 1 --usb-flash` (діагностична або релізна збірка з USB; для збірки без USB — `--usb-expected 0` і без `--usb-flash`) і `python tools/release_check.py --help` (перший рядок покаже аргументи; запускати з релізною прошивкою без DBG, як у M9)
   Очікується: усі сценарії ok (змін кадрів немає).
   Надіслати: підсумковий рядок кожного.

## 1. Два прогони стресу по 300 циклів (BT + телефон + USB + SD)
Прошивка: `pio run -e esp32dev_usb -t upload`.
1. Перевірка A: на `esp32dev_usb` не має бути рядків `[rsm]`.
2. Прогін 1: `python tools/m5c5_src_stress.py --ctl COMx --dbg COMy --cycles 300 --usb-flash --seed 1 --uart0-log m5c5_300_a.log`
3. Прогін 2 (після повного перезапуску плати): `python tools/m5c5_src_stress.py --ctl COMx --dbg COMy --cycles 300 --usb-flash --seed 2 --uart0-log m5c5_300_b.log`
4. Витягти події з логів (по кожному файлу, підстав імʼя):
   `python -c "import sys;[print(l.rstrip()) for l in open(sys.argv[1],encoding='utf-8',errors='replace') if 'новий min_free' in l or 'сторожа' in l or 'app у' in l or '[rsm]' in l]" m5c5_300_a.log > events_a.txt`
   `python -c "import sys;print(sum('[rsm]' in l for l in open(sys.argv[1],encoding='utf-8',errors='replace')))" m5c5_300_a.log`
Перед кожним прогоном СКИНЬ плату (EN/живлення): `min_free` рахується від старту і не скидається. Очікується: кількість `[rsm]` = 0; у підсумку `(б) min_free пристрою … ≥ 8192 → PASS`; рядок `(в) фаза глобального min_free: <фаза> …`; у `events_*.txt` останній «новий min_free» ≥ 8192 і без рядків «сторожа».
Надіслати: блок підсумку (від `================ M5c5` до кінця), `events_a.txt`, `events_b.txt` і самі `m5c5_300_a.log`, `m5c5_300_b.log`. Якщо min_free < 8192: назва фази з рядка `(в)` (нові фази: `usb-obegin`, `usb-ostep`, `scan-root`, `scan-dir`, `scan-lfn`, `scan-cache`) і два рядки «новий min_free» перед нею.

## 2. Зависання app після `bt -> sd/usb` (m9b_bt_switch)
Прошивка та сама (`esp32dev_usb`).
1. Команда: `python tools/m9b_bt_switch.py --ctl COMx --dbg COMy --iters 200 --to sd --log m9b_sd.log`
2. Команда: `python tools/m9b_bt_switch.py --ctl COMx --dbg COMy --iters 100 --to both --log m9b_both.log`
Очікується: у підсумку `Завислих …: 0`, `Розривів HB … : 0`, `READY посеред прогону: 0`, `РЕЗУЛЬТАТ: PASS`. Ітерації «БЕЗ ТЕЛЕФОНА» не рахуються: якщо їх понад чверть, переконайся, що телефон сам підключається, і повтори.
Надіслати: `m9b_sd.log`, `m9b_both.log`. Якщо є зависання: рядки `сторожа: app у <де> N мс` (вони показують, де саме стоїть app) і чи `відновлення` настало через ≈ залишок треку (це підтвердить гіпотезу про мʼютекс `AudioOut`).

## 3. Довге відтворення після D (резюме раз на 30 с)
Прошивка: `pio run -e esp32dev_usb_longplay -t upload`.
1. Команда: `python tools/m9_longplay.py --ctl COMx --dbg COMy --minutes 30 --src usb --log m9b_usb.log`
2. Команда: `python tools/m9_longplay.py --ctl COMx --dbg COMy --minutes 30 --src sd --log m9b_sd_long.log`
Очікується: записів резюме приблизно в 3 рази менше, ніж у M9 (≈60 за 30 хв замість ≈180); рядок `[rsm] nvs_write … dur_us=` присутній (лише на цьому env); `underrun` на годину менший за M9 (було 22 USB, 8 SD); розривів `TIME` > 1,5 с і перезавантажень немає.
Надіслати: обидва логи і рядок «підсумок» з underrun/год та статистикою записів (p50/p95/макс).

## 4. Пошук піку heap біля 8 КБ (якщо m5c5 дає min_free < 8192): журнал виділень
Прошивка: `pio run -e esp32dev_usb_heaptrace -t upload` (збірка може не злінкуватись, якщо в IDF немає якогось з обгорнутих символів: тоді надішли перші 15 рядків помилки), скинути плату.
1. Команда: `python tools/m5c5_src_stress.py --ctl COM7 --dbg COM5 --cycles 300 --usb-flash --seed 2 --uart0-log m5c5_trace.log`
2. Витягти знімок: `python -c "L=open('m5c5_trace.log',encoding='utf-8',errors='replace').read().splitlines();i=[n for n,l in enumerate(L) if 'новий min_free' in l][-1];print(*L[i:i+14],sep=chr(10))"`
Очікується: рядок «новий min_free …» і під ним до 10 рядків `trace k/n: +<мс> розмір <Б> Б, free після <Б> Б, задача <імʼя>`, потім `trace: найнижчий free після виділення …`. Надіслати: ці рядки. Вимір `min_free` на цій збірці НЕ порівнювати з іншими (трасування додає накладні витрати і трохи RAM).

## 5. Після додавання запасу під BT (kUsbScanBtSpike): повторити стрес і виміряти ціну
Прошивка: `pio run -e esp32dev_usb -t upload`, скинути плату.
1. Команда: `python tools/m5c5_src_stress.py --ctl COM7 --dbg COM5 --cycles 300 --usb-flash --seed 2 --uart0-log m5c5_300_f.log`
2. Тривалість USB-сканів (великі флешки; SD-скани ≈190 мс відкидаються), до і після (`m5c5_300_e.log` — до):
   `python -c "import re,sys;[print(f,'USB-сканів',len(v),'сер.',sum(v)//max(1,len(v)),'мс, макс',max(v or [0]),'мс') for f in sys.argv[1:] for v in [[int(m.group(1)) for l in open(f,encoding='utf-8',errors='replace') for m in [re.search(r'скан done: (\d+) мс',l)] if m and int(m.group(1))>1000]]]" m5c5_300_e.log m5c5_300_f.log`
Очікується: `(б) min_free … ≥ 8192 → PASS`; середній час USB-скану в f більший за e (на скільки — і є ціна). Надіслати: блок підсумку m5c5 і вивід команди з п. 2.

## 6. Heap реліз-збірки з BT + телефон (probe-env), по 3 хв
Для кожного з двох env окремо; телефон спарений, Bluetooth на ньому увімкнений, монітор порту закрито. Рядок `probe free=…` реліз друкує сам раз на 10 с (`HEAP_PROBE=1`); база M9: heap BT+телефон 17 364 Б (з USB) і 17 708 Б (без USB).
1. Що зробити: прошити `esp32dev_usb_release_probe`, скинути плату (EN).
   Команда: `pio run -e esp32dev_usb_release_probe -t upload`
2. Що зробити: увімкнути BT і зібрати рядки 3 хв (≈18 рядків). Плата не скидається при відкритті порту (DTR/RTS вимкнено).
   Команда: `python -c "import serial;s=serial.Serial();s.port='COM5';s.baudrate=460800;s.timeout=0.2;s.dtr=False;s.rts=False;s.open();s.write(b'SRC,bt\n');[print(l.rstrip()) for l in (s.readline().decode('utf-8','replace') for _ in range(900)) if 'probe free=' in l];s.close()"`
   Очікується: рядки виду `[…][E][heap] probe free=… largest=… min_free=…`; перші 1–2 до підключення телефона вищі, далі усталене значення BT+телефон.
   Надіслати: усі рядки. Якщо рядків немає, скажи: можливо, релізна консоль не приймає `SRC,bt` — тоді підключи S3 і надішли вивід `HELLO`/`SRC` замість нього.
3. Те саме для `esp32dev_release_probe` (без USB): `pio run -e esp32dev_release_probe -t upload`, скинути плату, та сама команда зі збору рядків.
Порівняти: усталений `free` проти бази M9 (17 364 / 17 708) і проти приросту Flash/RAM з таблиці звіту.

## 7. Збір мінімуму стеків зі стресу
Прошивка `esp32dev_usb`, плату скинути (EN). Таблицю стеків друкує підсумок `m5c5`, її треба зберегти у файл (`--log`).
1. Що зробити: 300 циклів зі збереженням підсумку.
   Команда: `python tools/m5c5_src_stress.py --ctl COM7 --dbg COM5 --cycles 300 --usb-flash --seed 1 --log m5c5_stacks.log --uart0-log m5c5_stacks_uart0.log`
2. Що зробити: витягти таблицю мінімумів стеків (заголовок + 9 задач).
   Команда: `python -c "L=open('m5c5_stacks.log',encoding='utf-8',errors='replace').read().splitlines();i=[n for n,l in enumerate(L) if l.startswith('Стеки (мін. вільно')][-1];print(*L[i:i+10],sep=chr(10))"`
   Очікується: усі 9 задач (BTC_TASK, BTU_TASK, BtAppT, app, audio, console, link_rx, link_tx, mp3), «найгірше» не нижче 1024 Б (поріг FAIL). Орієнтир з прогонів M9b: app ≈5 100, audio ≈3 300, link_rx ≈3 200, link_tx ≈2 030, console ≈1 920, BtAppT ≈1 980–2 010, mp3 2 972, BTC ≈6 650, BTU ≈6 540.
   Надіслати: ці 10 рядків; і якщо хоч одна задача нижче 1500 Б — ще повний блок підсумку.
