# TriadaOS — журнал работ

## 2026-12-28

- Проведён опрос (100+ пунктов, 8 раундов) → ТЗ зафиксировано в `docs/PLAN.md`.
- Написаны `docs/PLAN.md` и `docs/ARCH.md` (архитектура, контракты компонентов).
- Создан скелет репозитория `G:\TriadProject\TriadaOS`.
- Запущены 5 сабагентов (`zai-coding-plan/glm-5.3-flash`) на backend-компоненты:
  - A: `triada_nrf24` — драйвер, джаммер, спектр, BLE spam через nRF24.
  - B: `triada_subghz` — CC1101, `.sub`, record/replay, спектр.
  - C: `triada_ir` — `.ir`, протоколы, RMT, IR jammer.
  - D: `triada_wifi` — wifi.txt, SNTP, скан, deauth.
  - E: `triada_ble` — скан, BLE spam.
- UI/эмулятор/frontend сабагентам не отдаются (зона main-агента).
- Далее (main): ESP-IDF каркас, `triada_board`, `triada_gfx`, `triada_ui`, `tools/emulator`, интеграция backend'ов.
