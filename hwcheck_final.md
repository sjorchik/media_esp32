# hwcheck_final: фінальні перевірки релізу (M10)

## Умови проведення
- Телефон підключений до модуля, грає, лежить поруч (≤30 см від пристрою), екран вимкнений, інших застосунків немає.
- Велика флешка (≈1 200 треків) у гнізді.
- Для `release_check` — SD-картка з ≥2 папками; після нього збереженого телефона стерто (`BTFORGET`), тож спарити заново (`DBG,bt,pair` на консолі або `BTPAIR`).
- Крок 1 (`m9b_bt_switch`) запускати з `--state-timeout 60`: типові 5 с дають хибні «завислі» на USB із великою флешкою.

Порти: `COM7` — UART1 (контракт): USB-UART адаптер, адаптер TX→GPIO32, RX←GPIO33, GND, 921600, **S3 відʼєднано**. `COM5` — UART0 (консоль, 460800): штатний USB плати; через нього ж прошиваються діагностичні env. Один COM-порт одночасно тримає лише один процес: `pio device monitor` і сторонні скрипти на `COM5`/`COM7` закрити. Команди — PowerShell з кореня проєкту; один раз: `pip install pyserial`, `chcp 65001`.

**Найпростіше — оркестратор** (веде крок за кроком, питає Enter перед прошивкою й запуском, зберігає логи у `logs\`, у кінці дає таблицю PASS/FAIL/INFO):

```
python tools\final_check.py --step all
```

Окремі кроки: `--step panic`, `--step stress`, `--step probe`, `--step second_phone`. Інші порти: `--ctl COMx --dbg COMy`. Логи: `logs\final_<крок>_<час>.log` (весь вивід), `logs\final_<крок>_<час>_uart0.log` (UART0 із часовими мітками), `logs\final_summary_<час>.log` (таблиця). Код виходу 0 — усі виконані обовʼязкові кроки PASS (`$LASTEXITCODE`). Нижче — ті самі кроки вручну (команди оркестратора ідентичні). Самоперевірка без заліза: `python tools\final_check.py --selftest`.

## 0. Прошивка діагностичної збірки
- Що зробити: залити `esp32dev_usb` через UART0 (монітор закрито).
- Команда: `pio run -e esp32dev_usb -t upload --upload-port COM5`
- Очікується: наприкінці `[SUCCESS]`, у виводі `Hard resetting via RTS pin...`; плата стартує сама.
- Якщо інакше: `Could not open COM5` — порт тримає монітор чи скрипт, закрити; `Failed to connect` — тримати BOOT під час прошивки; інша помилка — надіслати.
- Надіслати: лише при помилці — останні 20 рядків виводу.

## 1. Пошук `PANIC` (1 000 ітерацій `bt → sd/usb`)
- Умови: телефон спарений, **підключений і грає**; велика флешка вставлена; BT на телефоні сам перепідключається. Прогін довгий (орієнтовно 2,5–4 год; це оцінка за параметрами скрипта, не вимір). Лог UART0 пише сам `m9b_bt_switch` (`--uart0-log`: він відкриває `COM5` сам), окремий `uart0_capture.py` паралельно **не запускати**: порт один. Файл дописується рядок за рядком, тож при обриві прогону все, що було, лишається.
- Команда:
```
python tools\m9b_bt_switch.py --ctl COM7 --dbg COM5 --iters 1000 --to both --state-timeout 60 --log logs\final_panic_manual.log --uart0-log logs\final_panic_manual_uart0.log
Select-String -Path logs\final_panic_manual_uart0.log -Pattern "Guru Meditation|Backtrace:|abort\(\)|assert failed|panic'ed"
(Select-String -Path logs\final_panic_manual_uart0.log -Pattern "медіамодуль WROOM").Count
```
- Очікується: рядки `[  N] sd|usb ОК  STATE за … с`; підсумок `Ітерацій 1000, з телефоном ≥ 750`, `Завислих …: 0`, `READY посеред прогону: 0`, `РЕЗУЛЬТАТ: PASS`; `Select-String` на аварії — порожньо; кількість банерів ≤ 1 (стартовий, якщо плату скинули перед прогоном). Критерій: 0 завислих, 0 перезавантажень, 0 `PANIC`. Ітерації «БЕЗ ТЕЛЕФОНА» не рахуються, але якщо їх понад чверть — прогін недійсний (оркестратор дає FAIL): перевір, що телефон сам підключається, і повтори.
- Якщо інакше: зависання — надіслати рядки `сторожа: app у <де> N мс`; `READY посеред прогону` > 0 або `PANIC` — надіслати весь `*_uart0.log` і фрагмент навколо першої аварії: `Select-String -Path logs\final_panic_manual_uart0.log -Pattern "Guru Meditation|Backtrace:" -Context 20,40`; `Немає HB` — перевірити проводку UART1 (код 2).
- Надіслати: блок підсумку (від `================ M9b` до кінця), таблицю оркестратора, а при FAIL — `logs\final_panic_*_uart0.log`. Файл UART0 зберігати завжди, навіть при PASS.

## 2. Стрес `m5c5` (300 циклів, seed 2)
- Умови: **скинути плату (EN)** перед запуском (`min_free` рахується від старту й не скидається, прогін кроку 1 його б забруднив); велика флешка в гнізді; телефон підключений, BT-музика доступна; та сама діагностична збірка.
- Команда: `python tools\m5c5_src_stress.py --ctl COM7 --dbg COM5 --cycles 300 --seed 2 --usb-flash --log logs\final_stress_manual.log --uart0-log logs\final_stress_manual_uart0.log`
- Очікується: `Цикли: ok 300 / fail 0 з 300`; `(б) min_free пристрою за весь прогін … ≥ 8192 → PASS`; таблиця стеків, «найгірше» ≥ 1 024 Б у всіх задач. Критерій: 300/300, `min_free` ≥ 8 192, мінімум стеків ≥ 1 024 Б. `underrun` 1–2 у SD — фон: `m5c5` у такому разі сам друкує `ПІДСУМОК: ПРОВАЛ (1)` (рядок `underrun=N`), оркестратор це показує як INFO і не рахує за FAIL; `underrun` > 2 — FAIL. Інші FAIL `m5c5` (heap, `READY` посеред прогону, розрив HB, мʼют) оркестратор лишає FAIL.
- Якщо інакше: `min_free` < 8192 — рядок `(в) фаза глобального min_free: …` і `Select-String -Path logs\final_stress_manual_uart0.log -Pattern "новий min_free"`; стек < 1024 — задача й значення з таблиці; цикли з FAIL — рядки `FAIL`.
- Надіслати: блок підсумку `m5c5` (від `================ M5c5` до кінця); при FAIL — ще `logs\final_stress_*_uart0.log`.

## 3. Heap реліз-збірок (probe), 2 прогони по 3 хв на кожну
- Умови: телефон спарений, BT увімкнено; монітор `COM5` закрито. Кожен прогін — після скидання плати (EN) і підключення телефона. Рядок `probe free=…` реліз друкує сам раз на 10 с. Реліз не приймає `DBG`, тому BT вмикається командою контракту по UART1 (`SRC,bt`), а `COM5` лише слухається.
- Команди (по черзі для кожної збірки; крок із `m8_heap_watch` виконати двічі, перед другим скинути плату):
```
pio run -e esp32dev_usb_release_probe -t upload --upload-port COM5
python tools\m7b_send.py COM7 "SRC,bt" --wait 3
python tools\m8_heap_watch.py --port COM5 --secs 180 --need-free 16500

pio run -e esp32dev_release_probe -t upload --upload-port COM5
python tools\m7b_send.py COM7 "SRC,bt" --wait 3
python tools\m8_heap_watch.py --port COM5 --secs 180 --need-free 17200
```
Між `m7b_send` і `m8_heap_watch`: підключити телефон до модуля й запустити музику.
- Очікується: ≈18 рядків `  N c  free=… largest=… min_free=…` (перші 1–2 до підключення телефона вищі); `ПІДСУМОК: зразків ≈18 | free мін/медіана/макс …`; `Нижче порогу …: 0 з N зразків`. Критерій: мінімальний `free` ≥ 16 500 Б для `esp32dev_usb_release_probe` і ≥ 17 200 Б для `esp32dev_release_probe`, у обох прогонах. Орієнтир M9 (усталений BT+телефон): 17 364 Б з USB, 17 708 Б без USB. Оркестратор додатково вимагає ≥ 10 зразків за прогін (менше — плата мовчала, FAIL).
- Якщо інакше: `Зразків немає` — збірка не `*_probe`, плата не скинулась або порт тримає інший процес; `free` нижче порогу — надіслати всі рядки прогону. Увага: `m8_heap_watch` бачить лише рядки `probe free=`; `PANIC` на цьому кроці він не шукає (перезавантаження видно як стрибок `free`/`min_free`).
- Надіслати: усі рядки обох прогонів кожної збірки та рядок `ПІДСУМОК` (`logs\final_probe_*.log`).

## 4. (необовʼязково) Другий телефон: `m5c5`, 100 циклів, seed 3
- Умови: діагностична збірка (після кроку 3 плата має release-probe, тож перепрошити); перший телефон вимкнути/забути на ньому BT, підключити другий; скинути плату (EN); велика флешка в гнізді.
- Команди:
```
pio run -e esp32dev_usb -t upload --upload-port COM5
python tools\m5c5_src_stress.py --ctl COM7 --dbg COM5 --cycles 100 --seed 3 --usb-flash --log logs\final_second_phone_manual.log --uart0-log logs\final_second_phone_manual_uart0.log
```
- Очікується: як у кроці 2 (`ok 100 / fail 0 з 100`, `min_free` ≥ 8 192, стеки ≥ 1 024 Б). Оркестратор: `python tools\final_check.py --step second_phone`; у таблиці крок позначено `*` і на код виходу не впливає.
- Якщо інакше: як у кроці 2.
- Надіслати: блок підсумку `m5c5` (і `*_uart0.log` при FAIL).

## 5. Теги й коміт (виконує власник; оркестратор git не запускає)
- Умови: усі обовʼязкові кроки 1–3 мають PASS (`python tools\final_check.py --step all` закінчився кодом 0).
- Історична довідка: команда нижче — для `release-1` (fw 1.0.0, proto 4). Для `release-2` (fw 1.1.0, proto 5) назву тегу й текст повідомлення задає власник.
- Команда:
```
git add -A; git commit -m "M9b"; git tag m9b-ok; git tag -a release-1 -m "media module 1.0.0, proto 4"; git push origin main --tags
```
- Очікується: коміт створено; `git push` показує `[new tag] release-1 -> release-1` і `[new tag] m9b-ok -> m9b-ok`.
- Якщо інакше: `tag 'm9b-ok' already exists` — перевірити `git tag -l m9b-ok` і `git log --oneline -3`, що він на потрібному коміті; відмова `push` — надіслати вивід повністю.
- Надіслати: `git log --oneline -3` і `git tag`.

## Що надіслати планувальнику (разом)
Підсумкову таблицю оркестратора (`logs\final_summary_*.log`); блоки підсумку `m9b`/`m5c5`; рядки `probe free=…`/`ПІДСУМОК` кроку 3; логи `*_uart0.log` (обовʼязково при будь-якому FAIL, у решті випадків — зберегти); вивід кроку 5.
