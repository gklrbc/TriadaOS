# TriadaOS — журнал работ

## 2026-12-28

### План и репозиторий
- Проведён опрос (100+ пунктов, 8 раундов) → ТЗ зафиксировано в `docs/PLAN.md`.
- Написаны `docs/PLAN.md` (ТЗ, дорожная карта M0–M6, распределение работ) и `docs/ARCH.md`
  (железо, структура, соглашения, контракты backend-компонентов, образ/Dual Boot).
- Создан репозиторий **https://github.com/gklrbc/TriadaOS** (public, MIT).

### Backend-компоненты (сабагенты `zai-coding-plan/glm-5.3-flash`, host-тесты MSVC)
- **A — `triada_nrf24`** — готово: спектр RPD, джеммер (7 пресетов, стратегии AUTO/CW/CW_REUSE/FLOOD/NOACK_SPAM),
  BLE-спам через nRF24, diag; тесты 557 проверок.
- **B — `triada_subghz`** — несколько попыток упали с `Rate limit reached for requests`; перезапущен.
- **C — `triada_ir`** — готово: Flipper `.ir`, NEC/NECext/Samsung32/SIRC12/15/20/RC5/RC5X/RC6/RAW,
  RMT TX/RX, IR-джеммер; host-тесты прошли.
- **D — `triada_wifi`** — готово: парсер `wifi.txt`, STA connect/disconnect, SNTP, скан, deauth
  (promiscuous RX + `esp_wifi_80211_tx`); тесты 113 проверок.
- **E — `triada_ble`** — готово: NimBLE scan + BLE spam (Apple/Google/Samsung/Microsoft/Random/All);
  тесты 146 проверок.

### UI (`triada_gfx` + `triada_ui`) — модульный, тёмная тема с синим акцентом
- `triada_ui_theme.[ch]` — вся палитра/метрики/шрифты в `TriadaTheme` (тема меняется одной структурой).
- `triada_ui_core.c` — стек экранов, wipe-переходы с синей полосой, статус-бар, футер, тосты,
  модальный confirm; `triada_ui_list.c` — виджет списка; экраны: `scr_desktop.c`, `scr_menu.c`,
  `scr_system.c`, `scr_selftest.c`, `triada_ui_apps.c` (реестр приложений + `triada_ui_register_app()`).
- Десктоп: часы 44px, дата, **анимированное лого TriadaOS** (три вращающиеся дуги вокруг монограммы T),
  виджеты батареи (%) и SD, футер-подсказки.
- `tools/emulator` — Win32-эмулятор (MSVC `build.bat`), окно 320×170 ×3 + `--shot out.bmp --keys "..."`.

### Прошивка (Main)
- `triada_board` — i80 ST7789 (10 МГц, vendor init, GAP_Y 35, RGB565 byte-swap, DMA-стрипы 8 строк),
  LEDC-подсветка, кнопки (UP hold = Back, SEL hold = OK long, DW repeat, SEL+UP/DW = Left/Right),
  общая SPI2 (CC1101 4 МГц, nRF24 4 МГц, SD SDSPI 4 МГц), АКБ NCR18650B (median 5 + EMA, USB-порог 4.35 В),
  SD `/sdcard` + `/ext/triadaos/settings.cfg`, self-test, дим через 180 с, deep sleep через 300 с
  (wake: UP/GPIO16 — единственный RTC-пин кнопок на ESP32-S3).
- `main/app_main.c` — NVS, board init, platform hooks, главный цикл (опрос кнопок → UI tick → flush).
- `triada_apps` — реальные экраны: **WiFi** (SNTP/скан/deauth), **2.4 GHz** (спектр 125 каналов,
  джеммер с пресетами/стратегиями и счётчиком хопов, nRF24 BLE spam, diag), **BLE** (скан, спам),
  **Infrared** (learn/send/save `.ir`, библиотека `/ext/infrared`, джеммер), **Files** (браузер SD).
- `build_merged_triadaos.bat` → `build_triada/triadaos_merged.bin` (DIO: bootloader@0x0, pt@0x8000, app@0x20000).
- Правки под IDF 5.4.1 в бэкендах: `esp_sntp_config_t` (wifi), `disc.itvl` (NimBLE), NimBLE роли
  CENTRAL/PERIPHERAL включены (иначе `ble_gap.c` IDF не компилируется).

- **Сборка прошла**: `build_merged_triadaos.bat` → `build_triada/triadaos_merged.bin`
  (1 289 040 байт, DIO-заголовок; app 0x11ab50, запас в разделе 72%).
  По пути поправлены: NimBLE роли (CENTRAL/PERIPHERAL), `esp_sntp_config_t` (wifi), `disc.itvl` (ble),
  формат-трункации в Files/IR, `tmp` в диагностике Sub-GHz, отсутствовавшая фабрика `wifi_scan_screen()`.
- **Sub-GHz (`triada_subghz`)** — сабагент B добил: 302 проверки, 0 ошибок; RMT TX/RX на GDO0 GPIO21.
- **Все 5 бэкендов готовы**, все экраны приложений подключены (Sub-GHz, 2.4 GHz, WiFi, BLE, IR, Files).

### Первый запуск на железе (успешно) и «кастом»-обновление
- Прошивка установлена через Momentum Dual Boot (`F:\firmware\triadaos_merged.bin`), работает.
- Пути на SD приведены к реальной раскладке карты (Flipper/Momentum-стиль в корне): `/triadaos/settings.cfg`,
  `/triadaos/wifi.txt`, `/subghz/`, `/infrared/`.
- **Темы**: `dark-blue`, `neon-purple`, `matrix` (рубленые углы), `sunset`, `ice`, `crimson` — выбор в
  System → Theme, сохраняется в `settings.cfg`; весь UI и splash следуют теме (`triada_ui_theme.c`).
- **Boot splash**: анимированный логотип (вращение + «выпадение» эмблемы), вордмарк, версия, прогресс-бар.
- **Обои рабочего стола**: `/triadaos/wall.raw` (320×170 RGB565), прошивка предзатемняет; инструмент
  `tools/wallpaper/make_wall.py` (конвертер любых картинок + генератор дефолтных обоев), дефолтные обои
  сгенерированы и лежат на карте.
- **Экранная клавиатура** (`scr_keyboard.c`): сетка 10×4 (abc/ABC/sym), mode/DEL/SPACE/CLR/OK,
  маскировка пароля; WiFi → Edit credentials редактирует `wifi.txt` прямо на устройстве.
- Эмулятор: флаги `--theme`, `--wall`, `--kbd`; проверены скриншоты тем, обоев и клавиатуры.

### Запланированные фичи (M2/M3 «потом»): Sub-GHz analyzer/brute + nRF24 MouseJack
- **Сабагент F (`triada_subghz`)**: анализатор OOK PWM (Princeton/PT2262: TE, биты, ключ,
  повторы, sync, инверсия; устойчив к ±25% джиттеру и мусору), `triada_subghz_pwm_build()`,
  движок брутфорса (start/step/stop/tried/total/current). Тесты: **666 проверок, 0 ошибок**.
- **Сабагент G (`triada_nrf24_mj.c`)**: промисскуитный ESB-сниффер (2 Mbps, CRC off, AW=2,
  noise-пайпы 55 55 / AA AA / A0..AD AA, парсер кадров по двум выравниваниям с CRC16-CCITT),
  фингерпринт целей MS / MS-crypt / Logitech, HID-инъекция (таблица ASCII→USB HID, кадры
  Microsoft 19 байт с чексуммой/XOR-шифрованием и Logitech 10 байт с wake-пакетом).
  Тесты: 557 (ядро) + **689 (MouseJack), 0 ошибок**.
- **UI (main)**: Sub-GHz — Analyzer, Brute force (бэнд, биты 10–24, TE, повторы, стартовый
  ключ hex, количество, прогресс), сохранение записи в `.sub` через клавиатуру, своя частота
  (290–930 МГц) в Read/Replay. 2.4 GHz — экран MouseJack (скан целей `[MS]/[MS*]/[LG]`,
  атака: ввод текста клавиатурой → HID-инъекция).

### Расширение протоколов и полировка (main, без сабагента)
- **Sub-GHz protocol pack** (написан вручную по публичным описаниям Flipper-протоколов):
  CAME (12/24), Nice FLO (12–24), GateTX (24), Linear (10) — декодеры в анализаторе,
  `triada_subghz_signal_build()` (один кадр для replay/анализа), `.sub` parse/serialize для этих
  протоколов (Flipper-совместимые Key/Bit/Protocol, без TE), Princeton-энкодер приведён к
  Flipper-волне (pilot HIGH TE + guard 30*TE). Тесты subghz: **928 проверок, 0 ошибок**.
- UI: в приложении Sub-GHz реплей идёт через `signal_build` (CAME/Nice/GateTX/Linear/Princeton/RAW),
  в карточке `.sub` — hold SEL = Analyzer; в Analyzer — анализ и файлов, и записи.
- **2.4 GHz**: расширенные настройки джеммера (PA −18…0 дБм, 1M/2M/250k, dwell, random hop, burst),
  **ESB sniffer** (кольцо из 24 пакетов + hex-дамп адреса/пейлоада).
- **Files**: превью файлов (текст или hex-дамп первых 1 КБ, скролл).
- **UI/UX**: векторные иконки в меню приложений (антенна, чип, WiFi, BLE-руна, IR, папка,
  ползунки, пульс) + шевроны + скроллбар; «USB logs» (off/error/warn/info/debug) в System
  (сохраняется в settings.cfg, применяется к esp_log); предупреждение о низком заряде (≤5%) и
  авто-уход в deep sleep; `triada_board_sleep_now()`.

### Багфиксы после теста на железе (v0.2.0)
- **Крэш при смене темы** (ребут в Momentum): `triada_theme_list()` возвращал указатель на первый
  элемент вместо массива указателей — System читал мусор как структуры. Сигнатура исправлена на
  `const TriadaTheme* const*`.
- **IR не работал** (send failed / jammer fail): в `triada_ir_esp.c` у TX-канала RMT было
  `trans_queue_depth = 0` — IDF 5.4 отклоняет (`ESP_ERR_INVALID_ARG`). Поставлено 4 (TX и jammer).
- **Не сохранялось на SD** («Cannot write SD», длинные имена): в sdkconfig был `FATFS_LFN_NONE` —
  имена длиннее 8.3 (`learned_01.ir`, длинные `.sub` и т.п.) не создавались/не читались. Включено
  `CONFIG_FATFS_LFN_HEAP=y`, `CONFIG_FATFS_MAX_LFN=255`.
- **WiFi SNTP**: добавлены числовые fallback-серверы (`162.159.200.1`, `216.239.35.0`) рядом с
  `pool.ntp.org`, `CONFIG_LWIP_SNTP_MAX_SERVERS=3`, отключена startup-задержка, таймаут 10 с,
  расширенные тосты причин (r=15/201/0/…).
- **Sub-GHz спектр**: раньше сканировал весь диапазон (шаг 1.2 МГц — сигнал пульта проскакивал);
  теперь окно ±1.5 МГц вокруг активной частоты (шаг ~48 кГц, settle 900 мкс под автокалибровку
  IDLE→RX), плюс **спектрограмма (waterfall)** — SEL переключает Bars / WF, история 40 строк.
- **Десктоп/сплэш переделаны** (без «нейрослопа»): плоская типографика — крупные часы, дата,
  пиксельный логотип в рамке, тонкие полосы BAT/SD без карточек; сплэш с тем же лого и тонкой
  полосой прогресса. Дефолтные обои-градиенты убраны с SD (фон — тема; свои обои через
  `/triadaos/wall.raw` и `make_wall.py` с простым дефолтным дизайном).
- **Меню Applications**: анимация прокрутки/выделения (слайд выделения и плавный сдвиг списка,
  ease-out 140 мс, tick-анимация).
- Версия прошивки: **v0.2.0**.

### Второй раунд багфиксов после железа (v0.2.x)
- **IR TX не излучал** (тост «IR sent», но пульт молчит): символ RMT с `duration1 = 0` трактуется
  железом как конец передачи — отправлялся только первый импульс. TX переписан по проверенной
  логике Momentum IR HAL: фазы упаковываются в полу-слова без нулевых длительностей (0→1 мкс,
  хвост 1 мкс/level0), канал создаётся заново на передачу (channel → carrier → copy encoder →
  enable → одна транзакция → wait → teardown). Джеммер — тот же порядок инициализации
  (carrier до enable), RX получил `invert_in = true` и статический буфер (минус 1 КБ стека).
- **WiFi SNTP**: заменён на собственный UDP NTP-клиент через lwIP-сокеты (48-байтный запрос
  NTPv3, парсинг transmit timestamp, settimeofday): серверы 162.159.200.1 (Cloudflare),
  216.239.35.0 (Google), 129.6.15.28 (NIST), затем pool.ntp.org; каждый шаг логируется.
- **Files / возможные падения**: убран `stat()` (тип из `d_type` readdir), свой qsort вместо
  libc-компаратора, статические буферы путей (стек меньше), отладочные логи; главный стек
  увеличен 8→16 КБ (глубокие цепочки UI + FATFS/RMT), TWDT 10 с.
- **Sub-GHz спектрограмма**: классическая тепловая палитра (синий→циан→зелёный→жёлтый→красный→
  белый), плюс новый экран **Frequency Analyzer** (пик частоты с параболической интерполяцией,
  dBm, полоса силы сигнала) — как в Momentum.
- **Host smoke/fuzz тест** (`tests/host_smoke`): реальные экраны `triada_ui` + `triada_apps` на
  стабах бэкендов, ASan-сборка MSVC: сценарные туры по всем приложениям + 60 000 случайных
  нажатий (60 390 шагов) — PASS без ошибок памяти.

### Третий раунд по железу (29.12)
- **RF Spectrogram перенесён из Momentum целиком** (`subghz_spectrogram_worker` + view):
  128 бинов, 7 полос (315/390/433 WIDE, 433 ISM, UHF WIDE, 868 ISM, 915 ISM), регистровый
  набор спектрограммы (IOCFG0=0x2F, MDMCFG3=0x7F, AGCCTRL2=0x07, AGCCTRL1=0x08, AGCCTRL0=0x30,
  MDMCFG4 650 кГц / 58 кГц для ISM), на каждый бин SIDLE→FREQ→**SCAL**→wait IDLE→SRX→2 мс→RSSI;
  палитра Momentum (-115..-35 дБм, 8 стопов), полноэкранный вид 320×170 с шапкой (band pill,
  PEAK MHz/dBm), легендой, частотами start/stop; SEL — пауза, LEFT/RIGHT/UP/DOWN — полоса.
  В ядро добавлены `triada_subghz_spec_configure()` и `triada_subghz_spec_measure()`;
  Bars-спектр и Frequency Analyzer переведены на то же калиброванное измерение (чанками по 16).
- **IR-полярность**: LED-драйвер Triada активен низким уровнем → RMT TX (и джеммер) с
  `invert_out = true`; после передачи/остановки GPIO17 паркуется в HIGH (LED выключен в простое).
- **WiFi/NTP**: отключён modem sleep (`WIFI_PS_NONE`), пауза 300 мс после подключения,
  UDP NTP-клиент переписан на неблокирующий сокет (как Bruce NTPClient): сначала pool.ntp.org
  (DNS), затем числовые 162.159.200.1 / 216.239.35.0 / 129.6.15.28; каждый шаг пишется в USB-лог.

### Дальше
- Проверить на железе: спектрограмму (7 полос, палитра, пауза), IR (светодиоды в простое не
  горят, отправка/джеммер работают), WiFi SNTP (по логам видно, какой сервер ответил).

### Четвёртый раунд по железу (29.12)
- **IR — полярность**: драйвер IR-светодиодов Triada активен **высоким** уровнем (LED_ON = HIGH,
  как в Bruce `boards/triada` и в Momentum IR HAL). В прошлом раунде полярность была понята
  наоборот; теперь `invert_out = false` для передачи и джеммера, `eot_level = 0`, а GPIO17
  паркуется в **LOW** при старте (`triada_ir_hw_init()` вызывается из `app_main`) и после каждой
  передачи / остановки джеммера — в простое светодиоды не горят.
- **WiFi / SNTP**: новое окно **WiFi → Sync time** — по одному сетевому шагу за тик с живым
  логом (SSID, `ip=… gw=…`, `dns=…`, результат каждого сервера): числовые NTP 162.159.200.1 /
  216.239.35.0 / 129.6.15.28, затем pool.ntp.org (DNS), при недоступности UDP/123 — **HTTP-фолбэк**
  (TCP/80 к 1.1.1.1 / 1.0.0.1, разбор заголовка `Date`); после `settimeofday` проверка и лог
  UTC-времени. В ядро добавлены чистые парсеры NTP-ответа и HTTP Date (host-тесты: 189 проверок),
  в ESP-часть — `triada_wifi_ntp_query`, `triada_wifi_http_time_query`, `triada_wifi_set_epoch`,
  `triada_wifi_describe_link`; после connect лог `connected: ip=… gw=… dns=…`.
- **Sub-GHz Receiver (Read / replay) в стиле Momentum**: верхняя плашка «частота / модуляция
  (AM650/AM270) / RSSI», живой список принятых сигналов (Princeton, CAME, Nice FLO, GateTX,
  Linear, PWM: биты, ключ, повторы; инверсные/PWM — как RAW), SEL — карточка сигнала (ключ
  крупно, биты/TE/частота, кнопки **Replay / Save .sub / Delete**). **hold SEL** (или LEFT) —
  Config: частота (8 пресетов + Custom MHz с клавиатуры; LEFT/RIGHT листают пресеты на месте),
  модуляция, повторы. Погодные пакеты в общий список не попадают — они идут в отдельный экран.
- **Read weather station**: портированы 26 декодеров Flipper Weather Station в чистый C11
  (`components/triada_subghz/src/triada_weather.c`): Oregon v1/2/3, LaCrosse TX / TX141TH-Bv2,
  Acurite 592TXR/606TX/609TXC/986/5n1, Ambient Weather, Bresser 3CH, Nexus-TH, GT-WT02/03,
  ThermoPRO-TX4, Solight TE44, Auriol HG0601/AHFL, Kedsum-TH, EMOS E601x, TX8300, Wendox W6726,
  Vauno EN8822C, BL999, inFactory-TH. Экран слушает 433.920 / 434.420 / 315.000 / 868.300 МГц
  (LEFT/RIGHT), показывает список датчиков (протокол, ID, температура/влажность) и нижнюю строку
  (канал, батарея, биты, число обновлений).
- **UI core**: после завершения анимации перехода экран перерисовывается заново (состояние,
  изменившееся в tick во время слайда, больше не теряется — ловилось на окне синхронизации WiFi),
  тост рисуется поверх финального кадра.
- **Momentum на SD**: `apps/SubGhz/weather_station.fap` уже лежит на карте, SHA-256 совпадает с
  `files.txt` — не трогал.
- Тесты: `triada_weather` — 625 проверок, 0 падений (26/26 декодеров, 24 round-trip + битые CRC +
  шум; Oregon-v1 и EMOS E601x — только шумовой тест, без синтетического кадра); `host_smoke`
  (MSVC ASan, 9 туров + 60 000 случайных шагов) PASS; `triada_subghz` 928, `triada_wifi` 189,
  `triada_ir`, `triada_nrf24` 557+689, `triada_ble` 146 — без падений. Прошивка собирается:
  `triadaos.bin` 0x12b500 (~1.23 МБ), merged `triadaos_merged.bin` 1 357 056 Б.

### Доработка после теста (29.12)
- **Sub-GHz приём**: если анализатор не распознал протокол, сигнал всё равно попадает в список как
  **RAW** (аналог Bin RAW в Momentum; фильтр мусора: ≥10 импульсов, ≥60 % длительностей в
  80..20000 мкс, дедуп одинаковых посылок в 1.5 с) — Replay / Save .sub работают и для него.
  Анализатор пробуется в обеих полярностях захвата и теперь идёт ДО проверки «погодный кадр»,
  так что известные протоколы не могут быть отфильтрованы как weather.
- **WiFi Sync time**: в лог добавлена причина отказа каждого зонда (`timeout`, `resolve failed`,
  `send err N`, `recv err N`, `connect err N`, `no Date header`, `wifi not connected`); после
  подключения — шаг стабилизации 800 мс с проверкой, что связь не отвалилась после DHCP
  (`WiFi dropped (r=...)`); на экране показываются последние 9 строк лога.

### Пятый раунд (29.12): полная механика Sub-GHz из Momentum
- Меню Sub-GHz перестроено под Momentum: **Read, Read RAW, Read weather station, Bruteforce,
  Saved, Analyzer, Frequency analyzer, RF Spectrogram, RF Spectrum, Chip status**.
- **Read (приёмник)**: живой список + карточка сигнала (**Send / Save .sub / Delete**).
  **Config** (hold SEL / LEFT): Frequency (8 пресетов + Custom MHz), Modulation (AM650/AM270),
  **Hopping** (OFF или порог удержания -90..-40 dBm; список частот Momentum: 315, 390, 430.5,
  433.92, 434.42, 868.35 МГц — пока RSSI выше порога, частота удерживается ~1 с, иначе переход
  на следующую), **Bin RAW** (по умолчанию **OFF**, как в Momentum), Reset to default.
  Порядок разбора захвата: анализатор протоколов (обе полярности) → проверка «погодный кадр» →
  Bin RAW. Bin RAW использует портированный валидатор Momentum `triada_binraw`
  (`check_remote_controller`: классы длительностей, TE, gap/recurring/rolling) + адаптивный
  порог RSSI (шум −85 дБм + 7 дБ, подстройка 0.2) и app-фильтр (≥128 сэмплов, ≥8 бит, только
  gap-кадры) — шум и «мусорные» посылки в список не попадают.
- **Read RAW**: отдельный экран в стиле Momentum — график RSSI (100 точек, порог пунктиром,
  «N spl.»), SEL = REC/Stop, после остановки кнопки **Erase / Send / Save**, hold SEL —
  непрерывная отправка (любая кнопка стоп), выход с несохранёнными данными — экран
  **Discard / Save**, сохранение в `RAW_NN.sub`; конфиг: Frequency / Modulation / RSSI Threshold
  (`-----` = без порога, −85…−40 дБм). Модель записи — `triada_rawrec` (субагент на
  zai-coding-plan/glm-5.3-flash): кольцо RSSI, сэмплы, порог, 146 проверок.
- **WiFi Sync time**: причина отказа показывается полностью (до 18 символов, напр.
  `connect err 113`). Диагностика с железа: 3 числовых NTP — timeout, pool.ntp.org —
  resolve failed, 1.1.1.1/1.0.0.1 — connection err → на сети `kv14` нет выхода в интернет/DNS
  (DHCP и ассоциация работают); прошивка тут ни при чём.
- Тесты: `triada_binraw` 32, `triada_rawrec` 146, `triada_weather` 625, `triada_subghz` 928,
  `triada_wifi` 189, `triada_ir`, `triada_nrf24` 557+689, `triada_ble` 146, `host_smoke`
  (ASan, тур subghz 125 шагов + 60 000 случайных шагов) — PASS. Прошивка: `triadaos.bin`
  0x12d640 (~1.24 МБ).

### Шестой раунд (29.12): паритет Sub-GHz Read с Momentum
- **Захват Read**: в кольцо захвата теперь доклеивается «висящий» хвостовой LOW-интервал (последний
  HIGH не завершался сменой уровня, и кадры, закрывающиеся по паузе — Holtek, Marantec, Marantec24,
  Hormann HSM, Cham_Code, Atomo/TWEE, FAAC/Alutech и др. — раньше не доходили до декодера)
  (`sg_rx_poll_capture`, резерв одного слота `SG_RX_CAPTURE_MAX-1`). Буфер захвата 1024 импульса,
  тишина 250 мс, RSSI опрашивается каждые 10 мс (пик для Bin RAW), длинные серии больше не
  разбиваются (насыщение 65535 без сдвига чётности HIGH/LOW), символы RMT до 512.
- **Оценка TE в анализаторе**: кандидаты TE строятся кластеризацией HIGH-импульсов (24 кластера,
  слияние кластеров в пределах 1.4×, производные c, c/2, c/3, сортировка по возрастанию) —
  одиночные глитч-спайки 60..150 мкс больше не ломают `min()`, из-за которого реальные CAME,
  Nice FLO, GateTX, Linear и Princeton с шумом не распознавались. Для 2T-протоколов добавлена
  проверка измеренного отношения long:short ≈ 2 (коды 1:2.75 вроде Doitrand не подменяются
  Nice FLO/CAME). Проверено на реальных захватах Momentum (`*_raw.sub`): CAME, Nice FLO, GateTX,
  Linear, Princeton, Doitrand, Holtek, Holtek_HT12X, MegaCode, Mastercode, CAME Atomo, CAME TWEE,
  Faac SLH, Alutech AT-4N, Marantec, Marantec24, Hormann HSM, LinearDelta3, Intertechno_V3,
  Hay21, GangQi, Somfy Telis, Somfy Keytis, Nice FloR-S — все распознаются (и на полном
  захвате, и на обрезанном до 1024).
- **Пакет расширенных декодеров** (портированы `feed()`-автоматы Momentum, чистый C11, без
  зависимостей; `components/triada_subghz/src/triada_proto_gN.c`, координатор `triada_proto_extra.c`,
  включается в `triada_subghz_analyze` после встроенных 5 статических и до generic PWM):
  - g1: Holtek, Holtek_HT12X, MegaCode, Mastercode
  - g2: CAME Atomo, CAME TWEE, Faac SLH, Alutech AT-4N
  - g3: Marantec, Marantec24, Hormann HSM, Cham_Code
  - g4: LinearDelta3, Intertechno_V3, Doitrand, Elplast
  - g5: Hay21, X10, GangQi, Beninca ARC (128 бит, key — первая половина)
  - g6: Somfy Telis, Somfy Keytis (80 бит, key — 56 бит данных), Nice FloR-S
  Ключи до 64 бит (`key64`/`key_wide` в `triada_subghz_analysis_t`), `bit_count`, `te_us`,
  `repeats` (число одинаковых полных кадров), `sync_ratio`.
- **Read / карточка**: расширенные декоды показываются с именем протокола, ключом, битами, TE и
  повторами (`has_key`), но отправляются/сохраняются как RAW-захват (встроенный `.sub`-сериализатор
  по-прежнему только для 5 статических протоколов, `triada_subghz_protocol_static`).
- Тесты: g1 96, g2 8150, g3 101, g4 224, g5 112, g6 119, `triada_subghz` 969 (включая
  глитч-спайки и отказ 1:2.75), `triada_binraw` 32, `triada_rawrec` 146, `triada_weather` 625,
  `host_smoke` ASan PASS (тур subghz 125 шагов + 60 000 случайных шагов). Прошивка:
  `triadaos.bin` 0x1310c0 (~1.19 МБ), merged `triadaos_merged.bin` 1 380 544 Б,
  SHA-256 `1F61C005FC1C89942AA233B75B874805607A0F3CFFA3631883D57D5C18FD9531` (лежит на SD:
  `F:\firmware\triadaos_merged.bin`).

### Седьмой раунд (29.12): полный порт механики Sub-GHz Read и Read RAW
- **Убран «мусор» из Read**: эвристический generic-PWM анализатор (и три подгона под TE)
  больше не участвует в приёме — в Read работают только настоящие декодеры протоколов.
  Проверено на реальных захватах Momentum (`*_raw.sub`): потоковые декодеры срабатывают
  ровно на своём протоколе (CAME 35 кадров, Nice FLO 7, GateTX 27, Linear 53, Princeton 8),
  ни один чужой захват не даёт ложных срабатываний.
- **Read — механика Momentum целиком**:
  - `subghz_worker`-фильтр (30 мкс): глитч-спайки складываются в текущий импульс без смены
    уровня, одинаковые уровни сливаются (`triada_sg_worker.c`).
  - Потоковые статические декодеры `princeton/came/nice_flo/gate_tx/linear` — точные
    `feed()`-автоматы Momentum (Princeton требует 24 бита и двух одинаковых кадров подряд,
    считает TE и Guard_time) (`triada_proto_static.c`).
  - Расширенный пакет g1..g6 (23 протокола) оценивается по скользящему окну 1024 импульса
    с учётом «висящей» хвостовой LOW-паузы; при срабатывании любого декодера приёмник
    сбрасывается, как `subghz_receiver_reset()`.
  - История 55 записей (в PSRAM/heap для RAW-копий): дедупликация по хэшу протокола в окне
    500 мс (повтор продлевает окно, как в Momentum), опция «Delete old signals» (иначе
    «FULL» и новые не пишутся), выбор новейшего сигнала, показ времени сигнала вместо ключа
    при выборе/добавлении (1.5 с), бейдж `NN/55 H B` в статус-строке (H — hopping, B — Bin RAW).
  - **Config**: Frequency, Modulation, Hopping/Hopping RSSI, Bin RAW (OFF), Ignore ReversRB2,
    Ignore Alarms, Ignore Sensors, Ignore Princeton, Ignore Nice FloR-S, Delete old signals,
    Reset to default (дефолты Momentum: фильтр Decodable, ignore 0, Bin RAW OFF, «Delete old» OFF).
  - **Bin RAW**: полный порт декодера `bin_raw.c` (`triada_binraw_decoder_*`: Reset/Write/
    BufFull/NoParse, захват по RSSI > адаптивный порог + 7 дБ, до 2048 отсчётов, анализ по
    падению RSSI, адаптация шума 0.2, сброс приёмника после кадра; результат — биты/TE/хэш/ключ).
  - Карточка сигнала: Send / Save .sub / Delete; hold SEL в списке — удалить выбранный;
    выход с принятыми сигналами — «Exit to Sub-GHz Menu? All unsaved data will be lost!».
- **Read RAW — полная механика записи**:
  - `triada_rawrec` переписан под `raw.c`: блок 512 сэмплов, `RAW_Data:` строки пишутся в
    `/sdcard/subghz/RAW_.sub` на лету (заголовок Flipper SubGhz RAW File, Frequency, Preset,
    Protocol RAW), знаковые длительности (+HIGH/−LOW), только смена уровня, 50 мкс < dur < 1 с.
  - Порог RSSI (`triada_thr_rssi_*`, порт `subghz_threshold_rssi.c`): «-----» (−90 dBm) —
    запись всего; иначе пауза записи после 10 подряд тиков ниже порога и мгновенное
    возобновление по одному тику выше; тик 100 мс, как в Momentum.
  - Вид: шкала бара 0..255 `(rssi+90)/2.7`, кольцо 100 точек (trace только пока above,
    иначе перезапись текущего слота), линия порога только при включённом пороге, счётчик
    `N spl.` = реально записанные импульсы.
  - Поток состояний: START (Config / REC) → REC (SEL stop, мигание REC) → IDLE
    (Erase / Send / Save; hold SEL на Send — непрерывная отправка; Erase удаляет RAW_.sub) →
    SAVED (New / Send / More: Decode / Rename / Delete); Save — переименование RAW_.sub в
    `RAW_NN.sub` с проверкой существования имени; выход из IDLE с несохранёнными данными —
    подтверждение с удалением временного файла; RAW_.sub без SD не создаётся («Requires an SD card»).
  - Send/Decode работают по загруженному RAW-сигналу (до 8192 импульсов в RAM, запись в файл
    не ограничена).
- Тесты: новые `triada_sg_worker` 401 (фильтр, порог, 5 потоковых декодеров: реальные кадры,
  обрезания, шум, API), `triada_rawrec` 94 (переписан), `triada_binraw` 90 (+декодер);
  `triada_subghz` 969, g1..g6 96/8150/101/224/112/119, weather 625, ir, wifi 189, nrf24,
  ble 146, `host_smoke` ASan PASS (тур subghz 125 шагов + 60 000 случайных шагов). Прошивка:
  `triadaos.bin` 0x132f40 (~1.20 МБ), merged `triadaos_merged.bin` 1 388 352 Б,
  SHA-256 `77970A39FFAB1A3F831A6E74CA8A6318CB0F4958175DA39D9544F29003587003`
  (SD `F:` на момент сборки не была подключена — файл в `TriadaOS\build_triada\triadaos_merged.bin`).

### Восьмой раунд (30.12): nRF jammer / возврат в Momentum
- **Причина «кидает в Momentum»**: TriadaOS ставится через Momentum Dual Boot (OTA-слот в
  состоянии `PENDING_VERIFY`), а bootloader Momentum собран с
  `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=1`. TriadaOS никогда не вызывал
  `esp_ota_mark_app_valid_cancel_rollback()`, поэтому **любой** сброс (паника, WDT, просадка
  питания) откатывал загрузку в Momentum. Теперь `app_main.c` подтверждает образ после подъёма
  UI (`app_update` добавлен в REQUIRES main) — TriadaOS остаётся целью загрузки после сбросов и
  выключений. Возврат в Momentum — как и раньше: Reset с зажатой UP (multiboot стирает otadata).
- **Диагностика сбросов**: при старте в лог пишется причина прошлого сброса
  (`reset reason=N (name)`) и, если это panic / int-wdt / task-wdt / wdt / brownout /
  power-glitch / cpu-lockup, показывается тост `Last reset: <причина>`.
- **nRF24 jammer**: `triada_board_delay_us()` больше не вызывает `vTaskDelay` для задержек
  >= 3 мс — все радио-задержки теперь busy-wait (`esp_rom_delay_us`), как в HAL Momentum
  (раньше 5 мс `Tpd2stby` в старте CW/CW_REUSE отдавали управление посреди
  последовательности регистровых записей). Старт/стоп джаммера берут общую блокировку SPI2.
- Тесты: `host_smoke` ASan PASS; прошивка `triadaos.bin` 0x134820 (~1.21 МБ), merged
  `triadaos_merged.bin` 1 394 720 Б, SHA-256
  `3F87875107E81EEB41581FE7F05265BF891F47298A838E8C07EA533B1CEC0EC2` (значение уточняется
  после сборки; файл лежит на SD `F:\firmware\triadaos_merged.bin`).

### Девятый раунд (30.12): точечный джаммер nRF24 (выбор цели)
- Порт механики источников каналов из Momentum (`nrf24_channel_source.c`, `scene_jam_activity_scan.c`,
  `scene_jam_wifi_scan.c`, `nrf24_wifi_scan.c`):
  - **Source** в меню джаммера: `Protocol` / `WiFi` / `Activity`.
  - **Protocol**: прежние пресеты (BT Classic, BLE Data, BLE Adv, Mouse 2.4G, Full 2.4, WiFi 2.4,
    Fixed CH) — BLE Adv глушит только 3 рекламных канала (nRF 2/26/80 = 2402/2426/2480 МГц).
  - **WiFi**: SEL по строке «WiFi AP» запускает скан ESP-IDF (`triada_wifi_scan`), найденные точки
    листаются LEFT/RIGHT; джаммер глушит 20-МГц полосу выбранной точки (центр ±10 МГц → каналы
    nRF24, напр. ch6 2437 МГц → 2427..2447 → nRF 27..47).
  - **Activity**: экран «Activity scan» — 10-секундный RPD-свип каналов 0..79 (по свипу каждые
    ~15 мс, живой график активности по каналам + прогресс-бар, SEL — завершить досрочно,
    hold UP — отмена). По окончании жадный выбор Top-8 каналов с активностью → «Smart Nch»
    (глушатся только они); если активности нет — «Wide 0-79»; LEFT/RIGHT переключает Smart/Wide,
    SEL — повторный скан. Это и есть «точечно по каналам устройства»: занятые каналы BT/BLE/Wi-Fi
    устройства определяются сканом, джаммер бьёт только по ним.
  - Старт джаммера на явном списке каналов: `triada_nrf_jam_start_list()` в ядре nRF24
    (клэмп конфига, тот же `nr_jam_begin` для всех стратегий; в `app_nrf24.c` каналы собираются
    под источник; при старте показывается «Jamming N ch»; без скана — подсказка «run scan first»).
- Тесты: `triada_nrf24` 589 (+32 на `triada_nrf_jam_start_list`: список, хопы только внутри списка,
  кэп 128, один канал, клэмп конфига, NULL/0) + mousejack 689; `host_smoke` ASan PASS (тур/фаззинг
  с новыми экранами). Прошивка: `triadaos.bin` 0x135260 (~1.21 МБ), merged
  `triadaos_merged.bin` 1 397 344 Б, SHA-256
  `EED0801DB764053A2FD0A3E8B5C0E46C4B14717D8DA0C08622655441B2B5752A` (залито на SD
  `F:\firmware\triadaos_merged.bin`).

### Десятый раунд (30.12): Universal remotes из Momentum + мгновенная отправка Saved IR
- **Saved remotes (.ir)**: SEL на сигнале сразу отправляет его (без плашки подробностей);
  подробности (протокол/адрес/команда/RAW/несущая) остались на удержании SEL.
- **Universal remotes** (полный порт `infrared_scene_universal*` + `infrared_scene_universal_common.c`):
  - 9 категорий как в Momentum: TVs, Audio, Projectors, LEDs, Fans, ACs, Blu-ray/DVD, Monitors,
    Digital Signs — с теми же наборами кнопок (`Power/Mute/Vol_up/Ch_next/Vol_dn/Ch_prev`, ...,
    `Off/Dh/Cool_hi/Heat_hi/Cool_lo/Heat_lo`, `Fast_ba/Fast_fo/Ok/Subtitle`, ...).
  - Библиотеки `ac.ir, audio.ir, bluray_dvd.ir, digital_sign.ir, fans.ir, leds.ir, monitor.ir,
    projectors.ir, tv.ir` (1 035 459 Б) скопированы из Momentum и вшиты в прошивку
    (`target_add_binary_data` → `.rodata.embedded`, без SD); доступ через
    `triada_ir_universal_asset()`.
  - Экран категорий (кол-во пультов по первой кнопке) → экран кнопок (кол-во сигналов) →
    брутфорс-экран: каждые 800 мс отправляется очередной кандидат из библиотеки, прогресс-бар и
    счётчик `N / M`, SEL — пауза; на паузе SEL — повторная отправка, DOWN/RIGHT — следующий,
    LEFT — предыдущий, UP — продолжить авто-скан; в конце `Scan complete`, SEL — заново.
  - Ядро: `triada_ir_file_parse_ex` принимает заголовок `IR library file`; новые
    `triada_ir_lib_find()` (смещения записей по имени кнопки) и `triada_ir_lib_read()`
    (разбор одной записи с offset); лимит RAW поднят 512 → 1024 (Flipper/Momentum parity),
    RMT TX буфер 1024 → 1100 символов (в библиотеках есть RAW до 959 таймингов).
  - Неподдерживаемые протоколы (Kaseikyo/NEC42/Pioneer/RCA) пропускаются на этапе скана,
    счётчики показывают только реально отправляемые сигналы (TV Power: 289 из 295).
- Тесты: `triada_ir` — новые `test_library_parse` (заголовок library, find/read, точный матч,
  RAW 600 таймингов) и `test_universal_catalogue` (все 9 категорий × кнопки против реальных
  файлов: 3147 отправляемых сигналов); `host_smoke` ASan PASS (тур Saved: SEL=send, hold=details;
  тур Universal: категории → кнопки → брутфорс пауза/шаг/повтор/резюм, пустая кнопка, категория
  без ассета). Прошивка: `triadaos.bin` 0x233320 (~2.2 МБ, 45% запаса), merged
  `triadaos_merged.bin` 2 437 920 Б, SHA-256
  `2A132AD0E2F95F44F348D56118B82E557FA82E378CFAD57FDEA0FCF97D505299` (залито на SD
  `F:\firmware\triadaos_merged.bin`).

### Momentum: причина постоянного свечения ИК-модуля (отчёт субагента)
- Momentum нигде не паркует GPIO17: `furi_hal_init_early()` паркует только CSN/CE, `furi_hal_init()`
  IR не трогает; до первого TX пин висит как input с внутренним weak pull-up (IDF default) →
  ключ Q1 открыт, светодиоды светятся и греются.
- После каждой отправки `furi_hal_infrared_async_tx_wait_termination()` удаляет RMT-канал, а
  `rmt_tx_del_channel()` в IDF 5.4.1 делает `gpio_output_disable()` + `esp_gpio_revoke()` →
  GPIO17 снова floating/weak-PU. Полярность (`invert_out=false`) и `eot_level=0` корректны.
- Минимальный фикс: парк GPIO17 в output LOW (1) в `furi_hal_init_early()` после блока NRF24_CE и
  (2) в конце `furi_hal_infrared_async_tx_wait_termination()` после `ir_state = InfraredStateIdle`.

### Одиннадцатый раунд (30.12): Universal remotes — режимы скорости
- В категориях Universal remotes первой строкой добавлена настройка **Speed** (SEL или
  LEFT/RIGHT переключают): `Slow 0.8s` (как было — успеваешь понять, какой сигнал сработал),
  `Fast 0.3s` (быстрый перебор), `Turbo` (без паузы, сигналы идут вплотную; у каждого кадра
  свой межкадровый gap в таймингах). По умолчанию Slow.
- На экране перебора текущий режим показан справа от `Signal: <протокол>`; удержание SEL
  (`OK LONG`) циклит скорость прямо на экране перебора (RUN/PAUSE/DONE), таймер следующей
  отправки пересчитывается под новую скорость; тост `Speed: ...`.
- Подсказки: RUN — `SEL pause  hold SEL speed  hold UP back`; DONE — `SEL restart  hold SEL
  speed  hold UP back`; на категориях — `SEL open/cycle`.
- Тесты: `host_smoke` ASan PASS (тур: Speed Slow→Fast→Turbo→Slow→Turbo, Turbo-проход 3
  кандидатов до DONE, рестарт, hold SEL Turbo→Slow, шаги/повтор/резюм, пустая кнопка, категория
  без ассета). Прошивка: `triadaos.bin` 0x233500, merged `triadaos_merged.bin` 2 438 400 Б,
  SHA-256 `53FEB751348A5E1559240BCEBF9374278F5CB44235450BE10DFA8CA8CED4ADDF` (залито на SD
  `F:\firmware\triadaos_merged.bin`).

### Двенадцатый раунд (30.12): WiFi — подключение из скана + SNTP, QWERTY-клавиатура, точка доступа с временем телефона
- **Наконец починен баг с временем**: `wifi.txt` с UTF-8 BOM (Блокнот Windows) теперь
  разбирается (BOM пропускается в `triada_wifi_parse_creds`), тест `test_creds_utf8_bom`.
- **Scan networks**: SEL на выбранной сети подключается к ней и сразу запускает экран
  SNTP-синка с этой сетью:
  - открытые сети (OPEN/OWE) — без пароля, сразу коннект;
  - защищённые — клавиатура пароля (если в `wifi.txt` уже есть этот SSID, поле предзаполнено
    сохранённым паролем: hold SEL — принять, CLR — стереть и ввести новый);
  - после успешного коннекта сеть сохраняется в `wifi.txt` (лог `Saved wifi.txt`), так что
    пункт «Sync time (SNTP)» потом работает с ней без ввода;
  - hold SEL — перескан; причины ошибок коннекта в логе: `Wrong password (r=...)`,
    `Network not found`, `Connect failed`; пустой `wifi.txt` больше не блокирует экран синка
    (подсказка «Use Scan networks to pick WiFi»).
- **Клавиатура QWERTY** (`scr_keyboard.c`): раскладка `qwe` / `QWE` / `sym`:
  `qwertyuiop` / `asdfghjkl@` / `zxcvbnm._-` / `1234567890`.
- **Phone time hotspot** (WiFi → Phone time hotspot): устройство поднимает открытую точку
  доступа **TriadaOS-AP** (192.168.4.1, канал 6, до 4 клиентов) и отдаёт мини-страницу с
  JS: телефон подключается, captive-portal (DNS catch-all `triada_wifi_dns_reply` + HTTP на
  80/53) сам открывает страницу, скрипт шлёт `GET /set?t=<Date.now()/1000>`; устройство
  применяет время через `settimeofday` (часовой пояс UTC+3), показывает часы и статус
  (`waiting for phone` → `phone opened page` → `time set from phone`), тост
  `Time synced from phone`. Выход — hold UP: AP останавливается, радио возвращается в STA.
  В `triada_wifi`: `triada_wifi_ap_start/stop/poll/status`, чистые `triada_wifi_http_query_time`
  (секунды/миллисекунды, диапазон 2020..2100) и `triada_wifi_dns_reply` (A → 192.168.4.1,
  AAAA/прочее → NOERROR без ответов).
- Тесты: `triada_wifi` 225 checks (BOM, разбор `t=`, DNS A/AAAA/ошибки), `host_smoke` ASan PASS
  (тур: Phone time hotspot, скан → открытая сеть без пароля → синк, защищённая сеть → ввод
  пароля в QWERTY → синк, hold SEL перескан). Прошивка: `triadaos.bin` 0x238ad0, merged
  `triadaos_merged.bin` 2 460 368 Б, SHA-256
  `24DAB1E6307B3169D939F70DEDD375FDE3F934F866A9AA547C84B788FB772A3D` (залито на SD
  `F:\firmware\triadaos_merged.bin`).
