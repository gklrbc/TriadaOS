# TriadaOS — архитектура и контракты

## 1. Железо Triada

| Узел | Пины / параметры |
|---|---|
| MCU | ESP32-S3R8, 16 МБ flash, 8 МБ octal PSRAM, 240 МГц |
| Дисплей | ST7789 320×170, **8-бит i80 parallel**: D0..D7 = 39,40,41,42,45,46,47,48; WR 8; RD 9 (HIGH); DC 7; CS 6; RST 5; BL 38; PWR_EN 15; PCLK 10 МГц; MADCTL MV\|MX, GAP_Y=35, инверсия, RGB565 byte-swap |
| Общая шина SPI2 | SCK 12, MOSI 11, MISO 13 |
| CC1101 | CSN 2, GDO0 21 (GDO2 не разведён) |
| nRF24 (E01-ML01DP5) | CSN 10, CE 3 (IRQ не разведён) |
| microSD | CS 1, SDSPI 4 МГц |
| IR | TX 17, RX 18 |
| Батарея | ADC GPIO4, делитель ×2; NCR18650B 3400 мАч (кривая разряда) |
| Кнопки | SEL 44, UP 16, DW 43 (на GND, active-low) |
| Консоль | USB-Serial-JTAG (115200) |

Питание/сон: `BOARD_PIN_PWR_EN` = GPIO15 (HIGH на старте). Сон: дим через 180 с, deep sleep через 300 с; пробуждение — любая кнопка (UP 16 / DW 43 / SEL 44, ext1 wakeup).

## 2. Структура репозитория

```
docs/PLAN.md, ARCH.md, PROGRESS.md
main/                         app_main + UI loop
components/triada_board/      hardware bring-up (main)
components/triada_sys/        settings(SD), files, version, time helpers (main)
components/triada_gfx/        canvas 320x170 RGB565, fonts, widgets (main)
components/triada_ui/         desktop/menu/apps/toasts/keyboard/animations (main)
components/triada_nrf24/      [subagent A]
components/triada_subghz/     [subagent B]
components/triada_ir/         [subagent C]
components/triada_wifi/       [subagent D]
components/triada_ble/        [subagent E]
tools/emulator/               Win32 host emulator (main)
tests/<component>/            host tests (MSVC cl via vcvars64.bat or clang)
```

## 3. Соглашения по коду
- C11, `#pragma once`, префикс `triada_<component>_` для публичных функций/типов.
- PUBLIC API — в `include/triada_<component>.h`; внутренние заголовки — в `src/`.
- Английские комментарии; никаких «stub»/TODO в сдаваемом коде.
- Юниты в именах: `_us` (микросекунды), `_ms`, `_hz`, `_mhz`, `_dbm`, `_pct`.
- ESP-IDF-специфика изолируется в файлах `*_esp.c` (или секциях `#ifdef ESP_PLATFORM`), чистая логика — в `*_core.c` (компилируется на ПК host-тестами).
- Ошибки: `bool`/`esp_err_t`; никаких падений/`assert` на неверных данных.
- CMakeLists.txt компонента — стандартный `idf_component_register(...)`.
- Никаких внешних managed-компонентов, только встроенные в ESP-IDF 5.4.1 (для BLE — встроенный NimBLE `bt`).

## 4. Транспорт SPI (как main отдаёт шину backend-компонентам)
Все SPI-устройства (SD, CC1101, nRF24) на одной шине SPI2. `triada_board` владеет блокировкой шины и SPI device-хэндлами. Backend получает колбэки:

```c
typedef struct {
    void* ctx;
    bool (*spi_txrx)(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len); /* one CS-framed full-duplex transfer */
    bool (*spi_lock)(void* ctx);   /* optional: hold bus for a burst; may be NULL */
    void (*spi_unlock)(void* ctx); /* optional; may be NULL */
    void (*delay_us)(void* ctx, uint32_t us); /* may be NULL -> busy wait */
} triada_spi_transport_t;
```
- `spi_txrx` сам поднимает/опускает CSN (через драйвер SPI2) и берёт глобальный bus-lock, если не удерживается `spi_lock`.
- Для nRF24 дополнительно: `void (*ce_set)(void* ctx, bool level);`
- Для CC1101: GDO0 обрабатывается внутри `*_esp.c` компонента (GPIO ISR / RMT), пины получает через параметры init.

## 5. Контракты backend-компонентов

> Имена/сигнатуры ниже — обязательный минимум. Можно добавлять функции/поля, но не ломать указанные.
> Формат ответа: `bool` (true=OK), размеры в `size_t`, буферы заполняет вызывающий.

### 5.1 `triada_nrf24` (subagent A)
```c
typedef struct {
    void* ctx;
    bool (*spi_txrx)(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len);
    void (*ce_set)(void* ctx, bool level);
    void (*delay_us)(void* ctx, uint32_t us);
} triada_nrf24_transport_t;

typedef struct triada_nrf24 triada_nrf24_t; /* opaque or full struct in header */

bool triada_nrf24_init(triada_nrf24_t* dev, const triada_nrf24_transport_t* t);
bool triada_nrf24_probe(triada_nrf24_t* dev);
void triada_nrf24_power_down(triada_nrf24_t* dev);
void triada_nrf24_diag(triada_nrf24_t* dev, char* out, size_t cap); /* CFG/RF/CH/STA/FIFO/... one line */

/* Spectrum: RPD scan, out[i] = 0/1 for channel ch_start+i */
bool triada_nrf24_spectrum_scan(triada_nrf24_t* dev, uint8_t ch_start, uint8_t* out, size_t count, uint16_t listen_us);

/* Jammer */
typedef enum {
    TRIADA_NRF_JAM_BT_CLASSIC = 0, /* default */
    TRIADA_NRF_JAM_BLE_DATA,
    TRIADA_NRF_JAM_BLE_ADV,
    TRIADA_NRF_JAM_MOUSE,          /* 2.4G mouse/dongle/gamepad */
    TRIADA_NRF_JAM_FULL,           /* whole 2.4 GHz ISM */
    TRIADA_NRF_JAM_WIFI,
    TRIADA_NRF_JAM_FIXED_CH,       /* single channel from cfg.fixed_ch */
    TRIADA_NRF_JAM_PRESET_COUNT
} triada_nrf_jam_preset_t;

typedef enum {
    TRIADA_NRF_STRAT_AUTO = 0,     /* preset default */
    TRIADA_NRF_STRAT_CW,           /* CONT_WAVE|PLL_LOCK carrier */
    TRIADA_NRF_STRAT_CW_REUSE,     /* RF24 startConstCarrier: CW + payload + REUSE_TX_PL */
    TRIADA_NRF_STRAT_FLOOD,        /* 32-byte random packets, 3-deep FIFO, CE high */
    TRIADA_NRF_STRAT_NOACK_SPAM,   /* tiny 2-byte NOACK packets, FAP style */
} triada_nrf_jam_strategy_t;

typedef struct {
    triada_nrf_jam_preset_t preset;
    triada_nrf_jam_strategy_t strategy;
    uint8_t pa_level;    /* 0=-18,1=-12,2=-6,3=0 dBm */
    uint8_t data_rate;   /* 0=1M,1=2M,2=250k */
    uint32_t dwell_us;   /* per channel; 0 = max-speed spin */
    bool random_hop;
    uint8_t burst_count; /* flood packets per channel */
    uint8_t fixed_ch;    /* 0..84 for FIXED_CH */
} triada_nrf_jam_cfg_t;

void triada_nrf_jam_defaults(triada_nrf_jam_cfg_t* cfg, triada_nrf_jam_preset_t preset);
const char* triada_nrf_jam_preset_name(triada_nrf_jam_preset_t preset);
const uint8_t* triada_nrf_jam_preset_channels(triada_nrf_jam_preset_t preset, size_t* count); /* NULL/0 for FULL */

bool triada_nrf_jam_start(triada_nrf24_t* dev, const triada_nrf_jam_cfg_t* cfg);
/* Hold the bus (spi_lock) around this call; runs hops until budget_us elapsed */
void triada_nrf_jam_step(triada_nrf24_t* dev, uint32_t budget_us);
void triada_nrf_jam_stop(triada_nrf24_t* dev);
uint32_t triada_nrf_jam_hops(const triada_nrf24_t* dev);
uint8_t triada_nrf_jam_current_channel(const triada_nrf24_t* dev);

/* BLE advertising spam transmitted by the nRF24 (1 Mbps GFSK, access address 0x8E89BED6) */
typedef enum {
    TRIADA_NRF_BLESPAM_APPLE = 0,
    TRIADA_NRF_BLESPAM_SAMSUNG,
    TRIADA_NRF_BLESPAM_GOOGLE,
    TRIADA_NRF_BLESPAM_MICROSOFT,
    TRIADA_NRF_BLESPAM_RANDOM,
    TRIADA_NRF_BLESPAM_MODE_COUNT
} triada_nrf_blespam_mode_t;
bool triada_nrf_blespam_start(triada_nrf24_t* dev, triada_nrf_blespam_mode_t mode);
void triada_nrf_blespam_step(triada_nrf24_t* dev, uint32_t budget_us);
void triada_nrf_blespam_stop(triada_nrf24_t* dev);
```
Требования к джаммеру:
- Пресеты-каналы: BT Classic = 24-канальный «рваный» список FAP/huuck `{32,34,46,48,50,52,0,1,2,4,6,8,22,24,26,28,30,74,76,78,80,82,84,86}`; BLE Data = чётные 2..80; BLE Adv = `{2,26,80}`; Mouse = чётные 2..80; WiFi = `{12,17,22,27,32,37,42,47,52,57,62,67,72}`; FULL = 0..84; FIXED_CH = `cfg.fixed_ch`.
- Стратегия AUTO: разумный дефолт на пресет (например, BT/FULL/MOUSE — CW_REUSE быстрый свип; BLE Adv — NOACK_SPAM по 3 каналам; WiFi — CW или NOACK_SPAM; задокументировать).
- PLL: помнить, что установка частоты ~130 мкс (даташит), а «spin» (dwell 0) даёт широкополосную «кашу»; поддержать оба режима.
- Оптимизация: минимум операций на хоп; RF_CH пишется одной 2-байтной транзакцией.
- `triada_nrf24_spectrum_scan` использует RPD (регистр 0x09 бит0), RX-режим, CE high ≥140 мкс на канал, потом возврат в standby.

### 5.2 `triada_subghz` (subagent B)
```c
typedef enum { TRIADA_SUBGHZ_BAND_315 = 0, TRIADA_SUBGHZ_BAND_433, TRIADA_SUBGHZ_BAND_868, TRIADA_SUBGHZ_BAND_915, TRIADA_SUBGHZ_BAND_COUNT } triada_subghz_band_t;

typedef struct {
    void* ctx;
    bool (*spi_txrx)(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len);
    void (*delay_us)(void* ctx, uint32_t us);
} triada_subghz_transport_t;

typedef struct triada_subghz triada_subghz_t;

bool triada_subghz_init(triada_subghz_t* dev, const triada_subghz_transport_t* t); /* pins/GDO0 handled in *_esp.c, configure via Kconfig or setters */
uint8_t triada_subghz_version(triada_subghz_t* dev); /* expect 0x14 */
bool triada_subghz_set_band(triada_subghz_t* dev, triada_subghz_band_t band);
bool triada_subghz_set_frequency(triada_subghz_t* dev, uint32_t freq_hz);

/* RSSI spectrum: fills out[i] in dBm (int8) for start_hz + i*step_hz, returns count */
size_t triada_subghz_spectrum_scan(triada_subghz_t* dev, uint32_t start_hz, uint32_t end_hz, uint32_t step_hz, int8_t* out_dbm, size_t max_points);

/* Raw OOK record (async, GDO0 edges) */
bool triada_subghz_record_start(triada_subghz_t* dev, uint32_t freq_hz);
/* returns number of durations (us) appended into out[]; call periodically */
size_t triada_subghz_record_poll(triada_subghz_t* dev, uint16_t* out, size_t max, bool* overflow);
void triada_subghz_record_stop(triada_subghz_t* dev);

/* Replay raw OOK timings */
bool triada_subghz_replay(triada_subghz_t* dev, const uint16_t* durations_us, size_t count, uint32_t freq_hz, uint8_t repeats);

/* Flipper .sub file */
typedef struct {
    char path[128];
    char protocol[24];    /* "Princeton", "RAW", ... */
    uint32_t frequency;   /* Hz */
    uint32_t key;         /* Princeton/static */
    uint8_t bit;          /* 24 etc */
    uint16_t te;          /* us */
    bool raw;
    uint16_t* raw_data;   /* durations (us), alternating high/low */
    size_t raw_count;
} triada_subghz_signal_t;

void triada_subghz_signal_free(triada_subghz_signal_t* sig);
bool triada_subghz_sub_parse(const char* text, size_t len, triada_subghz_signal_t* out); /* parse first signal in file text */
/* Serialize signal to Flipper .sub text; returns bytes written or 0 */
size_t triada_subghz_sub_serialize(const triada_subghz_signal_t* sig, char* out, size_t cap);
```
- Частоты: 315.00, 433.92, 868.30, 915.00 МГц (OOK/ASK, async, как Flipper `Ook650Async` / `Ook270Async`).
- `.sub` должен быть совместим с Flipper/Momentum: `Filetype: Flipper SubGhz Key File` / `... SubGhz RAW File`, `Version: 1`, `Frequency:`, `Preset:`, `Protocol:`, `Bit:`, `Key:`, `TE:`, `RAW_Data:`.
- Референс (read-only): `G:\TriadProject\momentum-triada\components\subghz\` и `lib\subghz\`.

### 5.3 `triada_ir` (subagent C)
```c
typedef enum { TRIADA_IR_TYPE_PARSED = 0, TRIADA_IR_TYPE_RAW } triada_ir_type_t;
typedef struct {
    char name[32];
    triada_ir_type_t type;
    char protocol[16];      /* NEC, NECext, Samsung32, Sony, RC5, RC6, RAW */
    uint32_t address;
    uint32_t command;
    bool has_extended;
    uint16_t frequency;     /* Hz (raw) */
    float duty_cycle;
    uint16_t* raw;          /* timings list (raw) */
    size_t raw_count;
} triada_ir_signal_t;

void triada_ir_signal_free(triada_ir_signal_t* sig);
/* Flipper .ir file: parse all signals from text; serialize one signal to text */
size_t triada_ir_file_parse(const char* text, size_t len, triada_ir_signal_t* out, size_t max);
size_t triada_ir_file_serialize(const triada_ir_signal_t* sigs, size_t count, char* out, size_t cap);

/* Protocol <-> timings */
bool triada_ir_encode(const triada_ir_signal_t* sig, uint16_t* out_us, size_t max, size_t* count);
bool triada_ir_decode(const uint16_t* timings_us, size_t count, triada_ir_signal_t* out); /* detects protocol, else RAW */

/* ESP port (RMT TX/RX) */
bool triada_ir_tx_send(const uint16_t* timings_us, size_t count, uint32_t carrier_hz, float duty);
bool triada_ir_rx_start(void);
size_t triada_ir_rx_poll(uint16_t* out_us, size_t max, bool* overflow);
void triada_ir_rx_stop(void);
bool triada_ir_jammer_start(uint32_t carrier_hz, bool modulated);
void triada_ir_jammer_stop(void);
```
- Формат `.ir` — Flipper (`Filetype: IR signals file`, `Version: 1`, `name:`, `type: parsed|raw`, `protocol:`, `address:`, `command:`, `frequency:`, `duty_cycle:`, `data:`).
- Протоколы: NEC (32), NECext (32), Samsung32, Sony (12/15/20), RC5, RC6, RAW. Тайминги — по Flipper infrared lib.
- Референс (read-only): `G:\TriadProject\momentum-triada\lib\infrared\`, `applications\main\infrared\`.

### 5.4 `triada_wifi` (subagent D)
```c
bool triada_wifi_parse_creds(const char* text, char* ssid, size_t ssid_cap, char* pass, size_t pass_cap); /* "ssid=..." / "password=..." lines */
bool triada_wifi_connect(const char* ssid, const char* pass, uint32_t timeout_ms);
void triada_wifi_disconnect(void);
bool triada_wifi_is_connected(void);
bool triada_wifi_sntp_sync(uint32_t timeout_ms); /* sets system clock via SNTP */

typedef struct { char ssid[33]; int8_t rssi; uint8_t channel; uint8_t authmode; } triada_wifi_ap_t;
int triada_wifi_scan(triada_wifi_ap_t* out, size_t max); /* sorted by RSSI desc, returns count or -1 */

/* Deauth */
int triada_wifi_ap_clients(const uint8_t bssid[6], uint8_t (*clients)[6], size_t max_clients, uint32_t listen_ms);
int triada_wifi_deauth(const uint8_t bssid[6], const uint8_t* clients, size_t count, uint32_t burst_ms);
```
- Wi-Fi creds файл: `/ext/triadaos/wifi.txt` (формат `ssid=...`, `password=...`, строки с `#` — комментарии; поддержать кавычки и UTF-8 SSID).
- Подключение только по явному вызову (без автоподключения). SNTP: pool.ntp.org, `settimeofday`.
- Deauth: promiscuous RX для сбора MAC клиентов (по BSSID), затем raw 802.11 deauth через `esp_wifi_80211_tx` (reason 7), burst; всё в STA-режиме на канале AP. Документировать ограничения IDF.

### 5.5 `triada_ble` (subagent E)
```c
typedef struct { char name[32]; uint8_t addr[6]; int8_t rssi; uint8_t addr_type; } triada_ble_dev_t;
typedef enum { TRIADA_BLE_SPAM_APPLE = 0, TRIADA_BLE_SPAM_GOOGLE, TRIADA_BLE_SPAM_SAMSUNG, TRIADA_BLE_SPAM_MICROSOFT, TRIADA_BLE_SPAM_RANDOM, TRIADA_BLE_SPAM_ALL, TRIADA_BLE_SPAM_MODE_COUNT } triada_ble_spam_mode_t;

bool triada_ble_init(void); /* NimBLE host init + sync */
int triada_ble_scan(triada_ble_dev_t* out, size_t max, uint32_t duration_ms); /* returns count or -1 */
bool triada_ble_spam_start(triada_ble_spam_mode_t mode, uint32_t interval_ms);
void triada_ble_spam_stop(void);
```
- NimBLE (встроенный в IDF 5.4: `bt` компонент). Реклама non-connectable, ротация payload'ов по таймеру (Apple, Google, Samsung, Microsoft, random; см. payload-таблицы в `G:\TriadProject\momentum-triada\applications\main\ble_spam\`).
- `Kconfig`/sdkconfig требования описать в README компонента.

---

## 6. Образы, сборка, установка

- `partitions.csv` — копия `multiboot`-раскладки Momentum (nvs 0x9000, phy_init, otadata 0x10000, factory app 0x20000 size 0x500000, otaupd, coredump, spiffs). Так merged-образ шьётся/ставится так же, как `Bruce_triada.bin`.
- Сборка: `idf.py -B build_triada -DFLIPPER_BOARD=triada set-target esp32s3` + build → `build_triada/triadaos.bin` (app) и merged `triadaos_merged.bin` (bootloader@0x0 + partition-table@0x8000 + app@0x20000), DIO header, 16 МБ.
- Установка через Momentum `Dual Boot → Files → /ext/firmware/triadaos_merged.bin → Install`: Dual Boot сам находит таблицу разделов (скан 0x8000..0x20000) и app (0x20000), кладёт app в пул (≤ 6 МБ). Возврат в Momentum — Reset + удержание UP (multiboot bootloader стирает otadata → factory).
- app_desc: `project_name` = `TriadaOS`, version из git tag/`v0.x`.

## 7. Форматы данных на SD
- Настройки: `/ext/triadaos/settings.cfg` (простые `key=value`, английские ключи; без файла — дефолты).
- WiFi: `/ext/triadaos/wifi.txt` (`ssid=...`, `password=...`).
- Совместимые папки: `/ext/subghz/`, `/ext/infrared/`, `/ext/badusb/` (Flipper-совместимо).
- Виджет-картинка: `/ext/triadaos/widget.raw` или `.png` (решим в gfx).

## 8. Тестирование на ПК
- Host-тесты: `tests/<component>/` — C-файлы + `run.bat` (MSVC: `call vcvars64.bat && cl /nologo /std:c11 ...`). Собирать только `*_core.c` (без ESP-IDF заголовков).
- Требование к backend-компонентам: чистая логика отделена от ESP-IDF и покрыта хотя бы базовыми тестами; ESP-часть — компилируемая в IDF 5.4.
