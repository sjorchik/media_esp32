# hwcheck_M9: фінальні перевірки власника

Позначення портів: `COM_UART1` — USB-UART адаптер на UART1 модуля (адаптер TX→GPIO32, RX←GPIO33, GND; S3 відʼєднано; 921600), `COM_UART0` — штатний USB плати (UART0, 460800). `pio device monitor` і скрипти не тримати відкритими разом на одному порту. Команди — PowerShell, з кореня проєкту.

## 1. Юніт-тести, збірка всіх env, розміри
- Команди:
```
pio test -e native
foreach ($e in 'esp32dev','esp32dev_test','esp32dev_usb','esp32dev_usb_poll','esp32dev_usb1m','esp32dev_release','esp32dev_usb_release','esp32dev_usb_release_uda','esp32dev_release_probe','esp32dev_usb_release_probe') { "=== $e"; pio run -e $e 2>&1 | Select-String -Pattern 'warning|error|RAM:|Flash:|SUCCESS|FAILED' }
```
- Очікується: `native` — усі тести зелені (у M8 було 413/413; M9 нових тестів не додає, лише два TEST_ASSERT у `test_proto_ver_is_4`); по кожному env — `SUCCESS`, жодного рядка `warning`/`error`, рядки `RAM:`/`Flash:` з `used N bytes`.
- Реліз має не перевищити M8 більш ніж на 512 Б (M8 + 512):

| env | RAM M8 → межа | Flash M8 → межа | RAM M9 | Flash M9 |
|---|---|---|---|---|
| esp32dev_release | 107 360 → 107 872 | 1 234 357 → 1 234 869 | | |
| esp32dev_usb_release | 107 656 → 108 168 | 1 272 593 → 1 273 105 | | |
| esp32dev_usb_release_uda | 107 656 → 108 168 | 1 272 605 → 1 273 117 | | |
| esp32dev (довідково) | 107 648 | 1 270 225 | | |
| esp32dev_usb (довідково) | 108 008 | 1 357 961 | | |

- Якщо інакше: є `warning` — надіслати повний рядок із файлом і номером; тест червоний — вивід `pio test -e native -v`; реліз вищий за межу — надіслати обидва числа.
- Надіслати: заповнену таблицю і останній рядок `pio test` («… test cases: … succeeded»).

## 2. Реліз на пристрої + release_check
- Залити реліз і перевірити банер:
```
pio run -e esp32dev_usb_release_uda -t upload --upload-port COM_UART0
pio device monitor -p COM_UART0 -b 460800
```
Очікується в монітор після скидання: рядок із `fw=1.0.0-release proto=4 build=esp32dev_usb_release_uda`, далі лише WARN/ERROR (або тиша). Закрити монітор.
- Умови: флешка з mp3 у гнізді CH376S на початку; картка SD з mp3 щонайменше з ДВОМА папками (інакше `scope_nav` = FAIL); телефон: Bluetooth вимкнено. Скрипт інтерактивний: на запит «Вийміть флешку» її треба фізично вийняти, почекати 3 с і лише потім натиснути Enter; далі він попросить вставити назад. Запуск:
```
chcp 65001
python tools\release_check.py COM_UART1 --usb 2>&1 | Tee-Object release_check_uda.log
```
- Очікується: таблиця «release_check: підсумок», останній рядок `FAIL 0 … РЕЛІЗ ПРОЙШОВ ПЕРЕВІРКУ`; рядки `ready READY,1.0.0,4` і `get_full GET src=usb` = PASS; `no_reboot 60 с спокою` = PASS; SKIP допустимі лише для `src_sd_nomedia*` (картка вставлена) і `meta_escape` (не задано `--expect-title`). Код виходу: `$LASTEXITCODE` = 0.
- Якщо інакше: FAIL у `m5c4`/`ready` з `fw=…` — залито не ту прошивку (перевірити банер); `get_full` — надіслати рядок із порядком кадрів; `no_reboot` — перезавантаження: підключити UART0-монітор і зняти причину; відсутній HB — перевірити проводку.
- Надіслати: `release_check_uda.log`.

## 3. Фінальний стрес (діагностичні збірки)
- Умови: велика флешка з mp3 у гнізді; телефон підключено (BT-музика доступна); S3 відʼєднано.
- USB-збірка, 300 циклів:
```
pio run -e esp32dev_usb -t upload --upload-port COM_UART0
python tools\m5c5_src_stress.py --ctl COM_UART1 --dbg COM_UART0 --cycles 300 --settle 70 --usb-flash --log stress_usb_300.log --uart0-log uart0_usb_300.log
```
- Без USB, 100 циклів:
```
pio run -e esp32dev -t upload --upload-port COM_UART0
python tools\m5c5_src_stress.py --ctl COM_UART1 --dbg COM_UART0 --cycles 100 --no-usb --log stress_nousb_100.log --uart0-log uart0_nousb_100.log
```
- Очікується: у підсумку два окремі рядки — `(а) мін. спостережений у станах …` (усталені значення, у BT+телефон ≈17,8 КБ) і `(б) min_free пристрою за весь прогін … → PASS`; `(б)` ≥ 8192 з USB (бази M8 9 056…9 692) і ≥ 9000 без USB (бази 10 320…10 688); `ПІДСУМОК: УСПІХ`.
- Якщо інакше: `(б)` нижче порога — надіслати лог і `uart0_*.log` (шукати «новий min_free» у логах HeapPhase); інший FAIL — як у M8.
- Надіслати: обидва `stress_*.log` (uart0-логи — лише при FAIL).

## 4. Довге USB-відтворення і контроль SD
- Умови: діагностична `esp32dev_usb` (з кроку 3, перепрошивати не треба, якщо вона вже залита, інакше команда з кроку 3); картку SD ВИЙНЯТИ; флешка з mp3 (багато треків); телефон BT вимкнено. Монітор закрито.
```
python tools\m9_longplay.py --ctl COM_UART1 --dbg COM_UART0 --minutes 30 --src usb --log longplay_usb.log
```
- Потім вставити картку SD з mp3 і контроль:
```
python tools\m9_longplay.py --ctl COM_UART1 --dbg COM_UART0 --minutes 30 --src sd --log longplay_sd.log
```
- Очікується (~31 хв кожен): рядки `[хв  N] underrun=… nvs=(…)` раз на хвилину; наприкінці підсумок: `underrun … на годину`, `Записи резюме … (≈ 1 запис / 10 с)`, `Розриви TIME > 1,5 с: N`, `Збіг розривів TIME із записами NVS: K з N`; `ПІДСУМОК: ПРОГІН ЗАВЕРШЕНО`. Порогів немає: це вимір, результат вирішує планувальник.
- Якщо інакше: `Записи резюме: рядків «[rsm] nvs_write» не бачено` — залито не діагностичну M9-збірку; `ПРОВАЛ` — було перезавантаження, розрив HB > 3 с або відтворення зупинилось (текст причини в підсумку); `Немає STATE,usb,play` — у гнізді немає флешки з mp3.
- Надіслати: `longplay_usb.log` і `longplay_sd.log` повністю.

## 5. BT
- Умови: реліз `esp32dev_usb_release_uda` залито (крок 2), телефон поруч, BT на телефоні вмикається за вказівкою.
1. Пара: `python tools\m7b_send.py COM_UART1 "SRC,bt" "BTPAIR" --wait 3`; на телефоні знайти пристрій і підключити. Очікується: `<- STATE,bt,idle,…`, `<- BT,pairing,`, після підключення `<- BT,connected,<імʼя телефона>`.
2. `python tools\m7b_send.py COM_UART1 "BTFORGET" --wait 3` — очікується `<- BT,disconnected,<імʼя>`; телефон більше не підключається сам.
3. Автозабування: знову пара (п. 1), на телефоні «забути пристрій»; потім `python tools\m7b_send.py COM_UART1 --listen 60` — очікується (після двох невдалих реконектів, що ініціює модуль) `<- BT,disconnected,…`, далі `<- BT,pairing,` (за контрактом при src=bt).
4. 10 хв відтворення BT: підключити телефон, грати музику 10 хв. Очікується безперервний звук, без `READY` у `--listen`-виводі: `python tools\m7b_send.py COM_UART1 --listen 600`.
5. BT→USB із телефоном: при підключеному телефоні `python tools\m7b_send.py COM_UART1 "SRC,usb" --wait 10`. Очікується `STATE,usb,scan…`, далі `STATE,usb,play` з треком, `BT,disconnected,…` не обовʼязково; звук USB, модуль не перезавантажується.
- Якщо інакше: надіслати весь вивід команди; для кроку 3 — повторити пару й надіслати вивід `--listen 60`.
- Надіслати: консольний вивід кроків 1–5.

## 6. Аналог до S3: рівні LVL по слотах
- Умови: аналог підключено до S3; діагностична збірка з кроку 3 або реліз (команди — по UART1, `DBG,lvl` — лише діагностична).
```
python tools\m7b_send.py COM_UART1 "SRC,usb" "LVL,usb,0" --wait 6
python tools\m7b_send.py COM_UART1 "LVL,usb,-20" --wait 3
python tools\m7b_send.py COM_UART1 "LVL,usb,0" "SRC,sd" "LVL,sd,-20" --wait 6
python tools\m7b_send.py COM_UART1 "LVL,sd,0" "SRC,off" --wait 3
```
- Очікується: подій у відповідь немає (`LVL` без підтвердження), рівень на аналоговому вході S3 при −20 дБ у 10 разів менший за амплітудою (на слух помітно тихіше); при `LVL,…,0` повертається. Те саме для слота `bt` (`SRC,bt`, `LVL,bt,-20`, `LVL,bt,0`). Діагностична збірка: `DBG,lvl` у моніторі показує застосовані значення (формат виводу в дампах не наведено).
- Якщо інакше: надіслати виміряні рівні по слотах (мВ або дБ) і вивід `DBG,lvl`.
- Надіслати: таблиця «слот → рівень при 0 дБ / −20 дБ».

## 7. (необовʼязково) Непідтримувані й рідкісні носії
Для кожної флешки (exFAT; MBR із reserved=32; GPT, де розділ не перший; mp3 з ID3v1 лише в кінці файлу): діагностична `esp32dev_usb`, вставити флешку, зачекати 5 с, виконати з UART1 `python tools\m7b_send.py COM_UART1 "GET" "SRC,usb" --wait 8`, у UART0-моніторі `DBG,usb,vscan`, `DBG,usb,vlist,5`, `DBG,usb,vtagn,1`.

| носій | команда | очікування | факт (заповнити) |
|---|---|---|---|
| exFAT | `GET`, `SRC,usb` | `MEDIA,<sd>,0` (ФС не підтримується), `SRC,usb` → `STATE,usb,idle` + `ERR,no_media` | |
| MBR reserved=32 | `SRC,usb`, `DBG,usb,vscan` | за контрактом `MEDIA,…,1` і скан знаходить mp3; якщо ні — це підтверджене обмеження | |
| GPT, розділ не перший | `SRC,usb`, `DBG,usb,vscan` | як вище | |
| ID3v1 з кінця файлу | `DBG,usb,vtagn,1` | теги з кінця файлу, якщо підтримується; якщо порожньо — підтверджене обмеження | |

Надіслати: заповнену таблицю і вивід `DBG,usb,vscan`.

## 8. Теги й коміти
- Порядок змінено відносно промпта: тег `m8-ok` має стояти на коміті M8, тому його ставлять ДО коміту M9, поки `HEAD` ще = M8 (якщо тег уже є — пропустити).
```
git tag -l m8-ok
git tag m8-ok
git add -A; git commit -m "M9"
git tag -a release-1 -m "media module 1.0.0, proto 4"
git push origin main --tags
```
- Очікується: `git tag -l m8-ok` друкує `m8-ok` (тоді другу команду не виконувати) або нічого (тоді виконати); коміт створено; `git push` показує `[new tag] release-1 -> release-1` (і `m8-ok`, якщо його щойно створено).
- Якщо інакше: `git tag m8-ok` каже «already exists» — тег є, продовжувати; відмова push — надіслати вивід.
- Надіслати: `git log --oneline -3` і `git tag`.
