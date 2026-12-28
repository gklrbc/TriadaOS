# TriadaOS

A lightweight, custom-written firmware for **Triada** — a handheld pentest multitool built on
LilyGO T-Display S3 (Basic) + CC1101 (Sub-GHz) + Ebyte E01-ML01DP5 (nRF24, 2.4 GHz) + microSD + IR
blaster + 3 buttons.

TriadaOS is the third firmware on the device: Momentum stays in `factory`, TriadaOS is installed
into the Dual Boot pool from a `.bin` on the SD card (`/ext/firmware/`). Return to Momentum —
press Reset while holding UP.

## Features (planned / in progress)

- Full-screen 320x170 UI (dark minimal, blue accent): desktop with widgets, app menu, status bar,
  toasts, on-screen keyboard, smooth transitions.
- System: battery gauge (NCR18650B curve), time via WiFi SNTP, brightness/timeouts, deep sleep,
  SD info, heap/PSRAM, self-test.
- **Sub-GHz (CC1101)**: RSSI spectrum (64 points around the active frequency) with
  **spectrogram/waterfall** view (classic heat palette; SEL toggles Bars/WF), **Frequency
  Analyzer** (peak frequency + dBm with sub-step interpolation), record/replay OOK (290–930 MHz),
  save captured signals as Flipper `.sub` (RAW / static protocols), on-device protocol analyzer
  (Princeton/PWM, CAME 12/24, Nice FLO, GateTX, Linear: TE, bits, key, repeats, inverted polarity),
  PWM brute force (bits, TE, start key, count, repeats), `.sub` browser/replay + analyze from file
  (315 / 433.92 / 868.3 / 915 MHz).
- **2.4 GHz (nRF24)**: 125-channel RPD spectrum, BLE advertising spam, jammer
  (BT Classic, BLE Data, BLE Adv, Mouse 2.4G, Full 2.4, WiFi 2.4, Fixed CH; PA level,
  data rate, dwell, random hop, burst, live hops/s), **ESB raw sniffer** (packet list + hex dump),
  **MouseJack**: promiscuous ESB scan for Microsoft / Logitech dongles + HID text injection.
- **WiFi**: credentials from `wifi.txt` on SD, SNTP sync, network scan, deauth.
- **BLE**: device scan, BLE spam.
- **IR**: learn/save/send (NEC, NECext, Samsung32, SIRC, RC5/RC5X, RC6, RAW), Flipper `.ir`
  library on SD (`/ext/infrared/`), IR jammer.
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

## Controls

- **UP / DW** — move, **SEL** — open/change, **hold SEL** — long action (save/reset), **hold UP** — back.
- **hold SEL + UP / DW** — Left / Right (band switch, value decrement/increment).
- Idle: dim after 3 min, deep sleep after 5 min (wake key: **UP** — the only RTC pin among the buttons).

## Status

Early development. See `docs/PLAN.md` (roadmap), `docs/ARCH.md` (architecture and component
contracts), `docs/PROGRESS.md` (work log).

## License

MIT — see `LICENSE`.
