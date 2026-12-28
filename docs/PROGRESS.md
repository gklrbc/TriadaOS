# TriadaOS — журнал работ

## 2026-12-28

### План и репозиторий
- Проведён опрос (100+ пунктов, 8 раундов) → ТЗ зафиксировано в `docs/PLAN.md`.
- Написаны `docs/PLAN.md` (ТЗ, дорожная карта M0–M6, распределение работ) и `docs/ARCH.md`
  (железо, структура, соглашения, контракты всех backend-компонентов, формат образа/Dual Boot).
- Создан репозиторий **https://github.com/gklrbc/TriadaOS** (public, MIT), коммит `e538a5c` —
  скелет + документация.

### Сабагенты (`zai-coding-plan/glm-5.3-flash`, только backend, без UI/эмулятора)
Запущены 5 параллельных задач:
- **A — `triada_nrf24`** (`ses_d424922b7ffeCTq1yk8M1lCbJW`): драйвер nRF24, джаммер
  (CW / CW+REUSE / FLOOD / NOACK_SPAM, 7 пресетов, AUTO-дефолты), RPD-спектр, BLE spam через nRF24,
  host-тесты с фейковым транспортом.
- **B — `triada_subghz`** (`ses_d424922b2ffeoB9jCoLYtMcnz0`): CC1101 (315/433.92/868.3/915, OOK async),
  record/replay через RMT на GDO0, RSSI-спектр, Flipper `.sub` parse/serialize.
- **C — `triada_ir`** (`ses_d424922b0ffe43oMzXFYgWl2Gb`): Flipper `.ir`, NEC/NECext/Samsung32/Sony/RC5/RC6/RAW,
  RMT TX/RX, IR jammer.
- **D — `triada_wifi`** (`ses_d42492252ffemy0l28or0dYUa6`): `wifi.txt`, STA connect, SNTP, скан сетей,
  deauth (promiscuous RX + `esp_wifi_80211_tx`).
- **E — `triada_ble`** (`ses_d42492250ffeWqw15X06SPqBOW`): NimBLE scan, BLE spam (Apple/Google/Samsung/Microsoft/Random).

### Дальше (main-агент, параллельно с сабагентами)
- ESP-IDF каркас проекта (`CMakeLists.txt`, `sdkconfig.defaults*`, `partitions.csv`, скрипт merged-образа).
- `triada_board` (i80-дисплей, кнопки, SPI2/SD/АКБ/сон), `triada_sys` (настройки на SD), `triada_gfx`,
  `triada_ui`, `tools/emulator` (Win32), затем интеграция backend'ов и MVP-0.
