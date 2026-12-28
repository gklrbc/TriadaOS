# TriadaOS — журнал работ

## 2026-12-28

### План и репозиторий
- Проведён опрос (100+ пунктов, 8 раундов) → ТЗ зафиксировано в `docs/PLAN.md`.
- Написаны `docs/PLAN.md` (ТЗ, дорожная карта M0–M6, распределение работ) и `docs/ARCH.md`
  (железо, структура, соглашения, контракты backend-компонентов, образ/Dual Boot).
- Создан репозиторий **https://github.com/gklrbc/TriadaOS** (public, MIT).

### Сабагенты (`zai-coding-plan/glm-5.3-flash`, только backend, без UI/эмулятора)
- **A — `triada_nrf24`**: пишет (`include/triada_nrf24.h`, `src/triada_nrf24_core.c`, тесты).
- **B — `triada_subghz`**: дважды поймал `Rate limit reached for requests` (z.ai coding plan),
  файлов пока нет — перезапущу, когда освободится квота (или напишу сам).
- **C — `triada_ir`**: в работе.
- **D — `triada_wifi`**: пишет (`include/`, `src/triada_wifi_{core,esp}.c`, тесты).
- **E — `triada_ble`**: пишет (`include/`, `src/triada_ble_{core,esp}.c`, тесты).

### Main-агент: UI-каркас + эмулятор (сделано)
- `components/triada_gfx`: canvas 320×170 RGB565, примитивы, 1bpp-шрифты (small 14px, medium 20px,
  big 44px), генератор шрифтов `tools/fonts/gen_fonts.py`.
- `components/triada_ui` — **модульный UI**:
  - `triada_ui_theme.[ch]` — вся палитра/метрики/роли шрифтов в `TriadaTheme` (смена темы = смена
    структуры, без правки экранов); тема по умолчанию `triada_theme_dark_blue`.
  - `triada_ui_core.c` — стек экранов, переходы (wipe + синий акцент), статус-бар, футер,
    тосты, модальный confirm, роутинг ввода.
  - `triada_ui_list.c` — переиспользуемый виджет списка (выделение, скроллбар, label/value).
  - Экраны отдельными файлами: `scr_desktop.c` (часы, дата, анимированный логотип, батарея %, SD),
    `scr_menu.c`, `scr_system.c` (батарея/яркость/таймауты/строки/SD/память/версия/сброс),
    `scr_selftest.c`, `triada_ui_apps.c` (реестр приложений + generic-страницы-заглушки).
  - Подключение реальных экранов приложений — одна функция `triada_ui_app_screen(app)`.
- `tools/emulator` — Win32-эмулятор (без зависимостей, MSVC `build.bat`): окно 320×170 ×3,
  клавиатура, `--shot file.bmp --keys "..."` для скриншотов. Собирается, сняты скриншоты
  desktop/menu/system/page/confirm — UI выглядит как задумано.

### Дальше
- ESP-IDF каркас (`CMakeLists.txt`, `sdkconfig.defaults`, `partitions.csv`, `build_merged_triadaos.bat`).
- `triada_board`: i80-дисплей, кнопки, SPI2 (SD/CC1101/nRF24), АКБ ADC, сон; `main` + `triada_sys`.
- Ревью и интеграция backend'ов A/D/E/C, перезапуск B.
