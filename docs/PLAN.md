# TriadaOS — план разработки

> Лёгкая кастомная прошивка для **Triada** (LilyGO T-Display S3 Basic + CC1101 + Ebyte E01 nRF24 + microSD + IR + 3 кнопки).
> Ставится **третьей** в Dual Boot (Momentum остаётся в `factory`). Публичный репозиторий, лицензия MIT.
> UI и комментарии в коде — на английском. Стек: **C11 + ESP-IDF 5.4.1**.

---

## 1. Требования (итог опроса)

### Общее
- Цель: **эксперимент**, третья прошивка в Dual Boot; Momentum не трогаем.
- Приоритет: **минимум функций, но идеально**.
- Платформа: только Triada. Репо: отдельный публичный **TriadaOS** (gklrbc/TriadaOS), MIT.
- Сборки: `.bin` для установки через Dual Boot с SD (`/firmware/`), публикуем по мере готовности.
- Bring-up из Momentum: можно взять **только отлаженный backend** (i80-дисплей, кнопки, SD, АКБ ADC, питание/сон); **UI — полностью новый**.
- Язык реализации — C (C11, ESP-IDF).

### UI / UX
- Полноэкранный **320×170**, тёмный минимализм, синий акцент; шрифты: мелкий для списков + крупный для заголовков.
- **Рабочий стол с виджетами** (часы, батарея %, лого/анимация, своя картинка с SD); **SEL** открывает меню приложений.
- Boot splash: свой логотип; плавные анимации; подсказки кнопок текстом внизу.
- Статус-бар: **батарея %, время, SD**.
- Кнопки как сейчас: UP/DW/SEL, hold UP = Back, SEL+UP / SEL+DW = Left/Right; двойного клика нет.
- Долгое SEL в приложении = настройки приложения; долгое DW — по контексту.
- Клавиатура: простая (сетка символов). Подтверждения: только опасных действий. Тосты: есть.
- Строк в списке — настраиваемо. Экран гаснет по таймауту (подсветка off): **дим 3 мин, сон 5 мин**. Будит любая кнопка.
- Низкий заряд: предупреждение + сон. Батарея: только %.
- Часы: текущее время, синхронизация по WiFi (SNTP).

### Система
- System/About: батарея, таймауты, инфо SD, heap/PSRAM, версия/сборка.
- **Self-test**: кнопки, IR петля, CC1101 VERSION, nRF probe, SD, АКБ.
- Настройки хранятся на **SD** (без SD — дефолты). Заводской сброс — пункт в System.
- Обновление/установка: `.bin` через **Dual Boot** (SD). Своего установщика нет: возврат в Momentum — Reset + удержание UP (загрузчик).
- Загрузка: желательно < 5 с; если дольше — анимация на splash.
- Логи в USB-консоль: по уровням, отключаемые.
- WiFi: **SNTP + скан сетей + deauth**. Сеть для SNTP — из файла на SD (`ssid`/`password`), подключение вручную, без автоподключения.
- BLE: **scan + spam**. BLE serial-мост — не нужен. Тяжёлое (Evil Portal, Marauder, Wardriving, beacon spam) — не нужно.

### Приложения
| Блок | Первая версия | Потом | Не нужно |
|---|---|---|---|
| Каркас + UI | рабочий стол, меню, настройки, батарея, SD, часы | — | — |
| WiFi | SNTP (wifi.txt с SD), скан, deauth | — | Evil Portal, Marauder, Wardriving, OTA |
| BLE | scan, spam | — | serial-мост |
| Self-test | кнопки, IR петля, CC1101, nRF, SD, АКБ | — | — |
| SubGHz CC1101 | спектр (переключаемые полосы), read/record, replay (повторы настраиваемо), `.sub` (Flipper), 433.92/315/868/915 | брутфорс, анализатор протоколов | SubGHz jammer, RAW-тайминги на экране |
| nRF24 | спектр (125 столбиков), джаммер (BT Classic, BLE Data, BLE Adv, Mouse 2.4G, Full 2.4, WiFi 2.4), BLE spam | MouseJacker, sniffer | — |
| IR | — | Learn/Save/Send, библиотека на SD, IR jammer, `.ir`, показ параметров | TV-B-Gone, RAW-редактор (не выбраны) |
| BadUSB / USB HID | — | — | BadUSB, HID, Ducky, USB CLI/MSC |
| Файлы | простой просмотр SD, папки совместимые с Momentum (`/ext`, `/subghz`, `/infrared`, `/badusb`), работает без SD | — | заметки |

- **Главная уникальная цель:** **рабочий nRF24-джаммер** (пресеты из списка выше + бонусом Fixed CH).
- Flipper-совместимость форматов (`.sub`, `.ir`) и папок — важна.

---

## 2. Архитектура (подробно — в `docs/ARCH.md`)

```
TriadaOS/
├─ docs/            PLAN.md, ARCH.md, PROGRESS.md
├─ main/            app_main, регистрация приложений, UI-цикл
├─ components/
│   ├─ triada_board   пины, i80-дисплей, SPI2, кнопки, АКБ, SD, сон   [main]
│   ├─ triada_sys     настройки(SD), файлы, время/форматирование       [main]
│   ├─ triada_gfx     320×170 canvas, шрифты, примитивы, картинки      [main]
│   ├─ triada_ui      экраны, виджеты, ввод, анимации, тосты, клавиатура [main]
│   ├─ triada_nrf24   nRF24 backend: CW/флуд/NOACK-спам, спектр, BLE spam [subagent]
│   ├─ triada_subghz  CC1101 backend: .sub, read/replay, спектр        [subagent]
│   ├─ triada_ir      IR backend: .ir, протоколы, RMT, jammer          [subagent]
│   ├─ triada_wifi    wifi.txt, connect, SNTP, scan, deauth            [subagent]
│   └─ triada_ble     BLE scan, BLE spam                               [subagent]
├─ tools/emulator/   ПК-эмулятор UI (Win32, без внешних зависимостей)  [main]
└─ tests/            host-тесты чистых модулей (cl / vcvars64)
```

Правила:
- Backend-компоненты **не зависят** от `triada_gfx/ui/board`; общение через транспортные колбэки (SPI txrx, CE, delay) и чистые функции. Всё, что можно проверить на ПК, выносится в `*_core.c` и тестируется host-тестами.
- Компоненты `triada_nrf24`, `triada_subghz`, `triada_ir`, `triada_wifi`, `triada_ble` пишут сабагенты — **без UI и эмулятора**.
- `triada_board`, `triada_sys`, `triada_gfx`, `triada_ui`, `main`, `tools/emulator`, docs — зона main-агента.

---

## 3. Распределение работ

### Main-агент (я)
1. Репо, скелет ESP-IDF проекта, `partitions.csv` (совместимый с multiboot), скрипт сборки merged-образа.
2. `triada_board`: пины, i80 ST7789 (10 МГц, вендорный init, GAP_Y=35, RGB565 swap), кнопки (UP/DW/SEL, hold UP=Back, SEL+UP/DW=Left/Right), SPI2 (SD 4 МГц + CC1101 + nRF24), АКБ ADC (медиана + кривая NCR18650B → %), сон/пробуждение, USB-Serial-JTAG логи.
3. `triada_sys`: настройки на SD (`/ext/triadaos/settings.cfg`), парсинг `wifi.txt`, пути, версия/сборка, заводской сброс, self-test glue.
4. `triada_gfx`: RGB565 canvas 320×170, шрифты (мелкий/крупный), примитивы, иконки/картинки с SD.
5. `triada_ui`: рабочий стол с виджетами, меню, статус-бар, тосты, клавиатура, диалоги, плавные анимации, подсказки; каркас приложений.
6. `tools/emulator`: Win32-окно 320×170 (x3), ввод с клавиатуры (UP/DW/SEL), рендер того же UI-кода на ПК.
7. Приложения: System/Self-test, WiFi (SNTP/scan/deauth UI), BLE (scan/spam UI), nRF24 (spectrum/jammer/BLE spam UI), SubGHz (spectrum/read/replay/.sub UI), IR (позже), Файлы.
8. Интеграция, ревью кода сабагентов, сборка, прошивка, `PROGRESS.md`, публикация в GitHub.

### Сабагенты (`zai-coding-plan/glm-5.3-flash`, параллельно, только backend)
| # | Компонент | Задача | Папки (только свои!) |
|---|---|---|---|
| A | `triada_nrf24` | nRF24L01+ драйвер + джаммер (CW, CW+REUSE, packet flood, NOACK-спам, пресеты), RPD-спектр, BLE-spam через nRF24 | `components/triada_nrf24/`, `tests/triada_nrf24/` |
| B | `triada_subghz` | CC1101: probe/band/частота, OOK async TX/RX, record/replay, RSSI-спектр, Flipper `.sub` parse/serialize | `components/triada_subghz/`, `tests/triada_subghz/` |
| C | `triada_ir` | Flipper `.ir` parse/serialize, протоколы NEC/NECext/Samsung32/Sony/RC5/RC6/RAW, RMT TX/RX, IR jammer | `components/triada_ir/`, `tests/triada_ir/` |
| D | `triada_wifi` | wifi.txt парсер, STA connect, SNTP, скан сетей, deauth (802.11 TX + promiscuous) | `components/triada_wifi/`, `tests/triada_wifi/` |
| E | `triada_ble` | NimBLE: скан BLE-устройств, BLE spam (Apple/Google/Samsung/Microsoft/random) | `components/triada_ble/`, `tests/triada_ble/` |

Сабагентам запрещено: трогать `triada_gfx`, `triada_ui`, `triada_board`, `main/`, `tools/emulator/`, `docs/`, чужие компоненты; писать UI/эмулятор. Можно читать `G:\TriadProject\momentum-triada` (Flipper/Momentum порт) как справочник по регистрам/форматам.

---

## 4. Дорожная карта (milestones)

### M0 — Планирование и скелет (сейчас)
- [x] Опрос, ТЗ, `PLAN.md`, `ARCH.md`.
- [x] Каркас репо (`README`, `LICENSE` MIT, `.gitignore`, структура папок).
- [x] Запуск 5 сабагентов (backend-компоненты).
- [ ] `git init`, первый коммит, создать публичный репо `gklrbc/TriadaOS`.

### M1 — MVP-0: каркас + UI + WiFi + Self-test
- ESP-IDF проект собирается, merged-образ ставится через Dual Boot и бутается.
- `triada_board`: дисплей, кнопки, SD, АКБ, сон.
- `triada_gfx` + `triada_ui`: рабочий стол (часы, батарея, лого, картинка), меню, статус-бар, тосты, клавиатура, плавные анимации, подсказки.
- `triada_sys`: настройки на SD, wifi.txt, System/About (батарея, таймауты, SD, heap/PSRAM, версия), заводской сброс.
- Self-test (кнопки, IR петля, CC1101 VERSION, nRF probe, SD, АКБ).
- WiFi приложение: SNTP (через wifi.txt), скан сетей.
- `tools/emulator`: Win32-эмулятор UI.
- Критерий: прошивка грузится в Dual Boot, все пункты работают на железе; эмулятор показывает тот же UI.

### M2 — SubGHz
- Спектр CC1101 (переключаемые полосы 300–348 / 387–464 / 779–928, баланс), read/record → replay, сохранение/загрузка `.sub`, выбор частоты 433.92/315/868/915 (кастомная частота — бонус).
- Критерий: записанный с пульта сигнал сохраняется в `.sub`, читается Momentum/Flipper, воспроизводится; спектр шевелится.

### M3 — nRF24 (флагман)
- Спектр 125 столбиков, BLE spam, джаммер: 6 пресетов, стратегии (CW, REUSE, flood, NOACK-спам), dwell/random/burst, счётчики; быстрый SPI-транспорт (LL) для максимального hop rate.
- Критерий: джаммер работает на реальных устройствах (насколько позволяет физика nRF24), c/s высокий; BLE spam виден телефоном.

### M4 — WiFi deauth + BLE scan/spam
- WiFi: скан → выбор AP → список клиентов → deauth (burst/continuous).
- BLE: скан устройств, spam-режимы с выбором.
- Критерий: работает на железе, не конфликтует с WiFi-сканом/SNTP.

### M5 — IR (позже)
- `.ir` parse/serialize, NEC/NECext/Samsung32/Sony/RC5/RC6/RAW, learn/save/send, библиотека на SD, показ параметров, IR jammer.
- Критерий: пульт TV ловится, сохраняется в `.ir`, шлётся обратно; файлы совместимы с Momentum.

### M6 — Полировка и релиз
- Иконки, виджет-картинка, тонкая настройка анимаций, README/скриншоты, GitHub public, теги релиза.
- Позже: брутфорс/анализатор SubGHz, MouseJacker/sniffer, Fixed CH в джаммере.

---

## 5. Критерии готовности (общие)
- Код на C11, компилируется ESP-IDF 5.4.1 без предупреждений; публичные API — в `include/triada_*.h`.
- Чистая логика покрыта host-тестами (там, где применимо).
- Никаких заглушек/TODO в сдаваемых модулях; ошибки обрабатываются.
- Прошивка работает без SD (дефолтные настройки) и с SD.
- Меню/настройки/тосты — на английском.

## 6. Риски
- **Размер app ≤ 6 МБ** (пул Dual Boot `0x920000–0xf20000`) — следим за размером.
- **Интеграция кода сабагентов**: API-контракты в `ARCH.md`, ревью и сборка на стороне main; что можно — проверяется host-тестами.
- **nRF24-джаммер**: физика (1 МГц против 79 МГц, AFH/ARQ) — делаем максимум (быстрый свип, флуд, NOACK-спам, пресеты) и честно документируем.
- **WiFi/BLE**: RAM (NimBLE + WiFi + 8 МБ PSRAM), конфиг IDF; деаутентификация требует promiscuous + raw TX.
- **Эмулятор**: без внешних зависимостей (Win32 GDI).

## 7. Ближайшие шаги
1. Создать репо `gklrbc/TriadaOS` (public, MIT), запушить скелет.
2. Сабагенты пишут backend-компоненты (A–E).
3. Main: ESP-IDF каркас + `triada_board` + `triada_gfx` + `triada_ui` + эмулятор.
4. Собрать MVP-0, прошить через Dual Boot, показать тебе.
