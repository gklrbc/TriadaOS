# TriadaOS

A lightweight, custom-written firmware for **Triada** — a handheld pentest multitool built on
LilyGO T-Display S3 (Basic) + CC1101 (Sub-GHz) + Ebyte E01-ML01DP5 (nRF24, 2.4 GHz) + microSD + IR
blaster + 3 buttons.

TriadaOS is the third firmware on the device: Momentum stays in `factory`, TriadaOS is installed
into the Dual Boot pool from a `.bin` on the SD card (`/ext/firmware/`). Return to Momentum —
press Reset while holding UP.

## Features

- Full-screen 320x170 UI (dark minimal, blue accent): desktop with widgets, app menu, status bar,
  toasts, on-screen keyboard, smooth transitions.
- System: battery gauge (NCR18650B curve), time via WiFi SNTP, brightness/timeouts, deep sleep,
  SD info, heap/PSRAM, self-test.
- **Sub-GHz (CC1101)** - Momentum mechanics ported to the 320x170 UI:
  - **Read**: live receiver (frequency / modulation / RSSI strip, history of decoded signals:
    Princeton, CAME 12/24, Nice FLO, GateTX, Linear, generic PWM, plus Momentum protocol decoders
    Holtek, Holtek_HT12X, MegaCode, Mastercode, CAME Atomo, CAME TWEE, Faac SLH, Alutech AT-4N,
    Marantec, Marantec24, Hormann HSM, Cham_Code, LinearDelta3, Intertechno_V3, Doitrand,
    Hay21, X10, GangQi, Beninca ARC, Somfy Telis, Somfy Keytis, Nice FloR-S, Elplast; optional
    **Bin RAW**),
    signal info card with **Send / Save .sub / Delete**, **Config**: Frequency (8 presets +
    custom MHz), Modulation (AM650/AM270), **Hopping** (OFF or stay threshold -90..-40 dBm over
    Momentum's hopper list), **Bin RAW** (OFF by default; Momentum's validator + adaptive RSSI
    gate), Reset to default.
  - **Read RAW**: RSSI trace graph with threshold line and `N spl.` counter, SEL = REC / Stop,
    then **Erase / Send / Save** (hold SEL = continuous repeat, Save = `RAW_NN.sub`, exit guard
    for unsaved captures), config with Frequency / Modulation / RSSI Threshold.
  - **Read weather station** (Oregon v1/v2/v3, LaCrosse, Acurite, Bresser, Ambient Weather and
    more - `components/triada_subghz/include/triada_weather.h`), **Bruteforce**, **Saved**
    (`.sub` browser/replay + analyze), **Analyzer**, **Frequency Analyzer**, **RF Spectrogram**
    (full Momentum port: 128 bins, 7 bands, per-bin SCAL calibration, heat palette),
    **RF Spectrum** (calibrated RSSI bars), **Chip status**; 290-930 MHz.
- **2.4 GHz (nRF24)**: 125-channel RPD spectrum, BLE advertising spam, jammer
  (BT Classic, BLE Data, BLE Adv, Mouse 2.4G, Full 2.4, WiFi 2.4, Fixed CH; PA level,
  data rate, dwell, random hop, burst, live hops/s), **ESB raw sniffer** (packet list + hex dump),
  **MouseJack**: promiscuous ESB scan for Microsoft / Logitech dongles + HID text injection.
- **WiFi**: credentials from `wifi.txt` on SD, time sync screen with live progress log
  (numeric NTP servers + pool.ntp.org, plain-HTTP Date fallback when UDP/123 is filtered),
  network scan, deauth.
- **BLE**: device scan, BLE spam.
- **IR**: learn/save/send (NEC, NECext, Samsung32, SIRC, RC5/RC5X, RC6, RAW), Flipper `.ir`
  library on SD (`/ext/infrared/`), IR jammer (active-high blaster LEDs, parked off in idle).
- **Files**: SD browser with text / hex preview of files (first 1 KB).
- **System**: menu with vector icons, theme picker, USB log level (off/error/warn/info/debug),
  low-battery warning + auto sleep.
- Works with or without the SD card; settings live in `/ext/triadaos/settings.cfg`.

## Build

1. Install ESP-IDF v5.4.1 and set `ESP_IDF_DIR` / `IDF_TOOLS_PATH` (or use the defaults
   `D:\esp\esp-idf` / `D:\esp\espressif`).
2. Run `build_merged_triadaos.bat` → `build_triada\triadaos_merged.bin`
   (DIO header: bootloader @0x0, partition table @0x8000, app @0x20000; ~1.2 MB).
3. `tools/emulator/build.bat` builds the Win32 host UI emulator (no hardware needed).

## Install (Momentum Dual Boot)

1. Copy `build_triada\triadaos_merged.bin` to the SD card as `/ext/firmware/triadaos_merged.bin`.
2. In Momentum open **Dual Boot**, select `triadaos_merged.bin` and install it.
3. Boot TriadaOS from Dual Boot. To return to Momentum: press Reset while holding **UP**.

## Customization

- **Themes** (System → Theme, saved in `settings.cfg`): `dark-blue`, `neon-purple`, `matrix`
  (square corners), `sunset`, `ice`, `crimson`. The whole UI — desktop, menus, apps, boot splash —
  follows the theme; adding one is a single struct in `triada_ui_theme.c`.
- **Wallpaper** (optional): default desktop is a flat theme background with clock, date and a framed
  pixel logo. Put a 320x170 RGB565 raw at `/triadaos/wall.raw` for your own picture (the firmware
  pre-dims it so text stays readable). `tools/wallpaper/make_wall.py` converts any image, or builds a
  minimal grid design: `python make_wall.py --default --out wall.raw` / `python make_wall.py photo.jpg`.
- **Boot splash**: animated logo spin-up + progress bar in the active theme.
- **On-device keyboard**: WiFi → Edit credentials writes `wifi.txt` to the SD card without a PC.

## SD card layout

On the card (as seen on a PC) the folders sit at the root, like Momentum/Flipper
(inside the firmware the card is mounted at `/sdcard`):

- `/triadaos/settings.cfg` — settings (`brightness=`, `dim_sec=`, `sleep_sec=`, `list_rows=`).
- `/triadaos/wifi.txt` — `ssid=...` / `password=...` for SNTP time sync and deauth.
- `/subghz/` — Flipper `.sub` files; `/infrared/` — Flipper `.ir` files.
- `/firmware/` — firmware images for Momentum Dual Boot (`triadaos_merged.bin`).
- `/apps/` — Momentum external apps (e.g. `apps/SubGhz/weather_station.fap`);
  TriadaOS does not touch them and has its own **Read weather station** screen.

## Controls

- **UP / DW** — move, **SEL** — open/change, **hold SEL** — long action (save/reset), **hold UP** — back.
- **hold SEL + UP / DW** — Left / Right (band switch, value decrement/increment).
- Idle: dim after 3 min, deep sleep after 5 min (wake key: **UP** — the only RTC pin among the buttons).

## Status

Early development. See `docs/PLAN.md` (roadmap), `docs/ARCH.md` (architecture and component
contracts), `docs/PROGRESS.md` (work log).

## License

MIT — see `LICENSE`.
