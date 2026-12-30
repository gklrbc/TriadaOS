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
  - **Read**: full Momentum receiver mechanics - live 30 us edge filter (`subghz_worker`:
    spike folding + same-level merge), streaming static decoders (GateTX, Nice FLO, CAME,
    Princeton double-decode rule, Linear) and the extended pack (Holtek, Holtek_HT12X, MegaCode,
    Mastercode, CAME Atomo, CAME TWEE, Faac SLH, Alutech AT-4N, Marantec, Marantec24,
    Hormann HSM, Cham_Code, LinearDelta3, Intertechno_V3, Doitrand, Elplast, Hay21, X10,
    GangQi, Beninca ARC, Somfy Telis, Somfy Keytis, Nice FloR-S, Nice One); no generic PWM
    heuristics. 55-entry history with protocol hash dedupe inside 500 ms, optional
    "Delete old signals", selection shows the signal time instead of the key for 1.5 s, status
    bar `NN/55` + `H` (hopping) / `B` (Bin RAW) badge, "Exit to Sub-GHz Menu? All unsaved data
    will be lost!" guard. **Config**: Frequency (8 presets + custom MHz), Modulation
    (AM650/AM270), Hopping / Hopping RSSI (OFF or stay threshold -90..-40 dBm over Momentum's
    hopper list), **Bin RAW** (OFF by default; Momentum's RSSI-gated decoder with adaptive noise
    floor and 2048-sample capture), Ignore ReversRB2 / Alarms / Sensors / Princeton /
    Nice FloR-S, Delete old signals, Reset to default. Signal info card: **Send / Save .sub /
    Delete**; hold SEL on a list item deletes it.
  - **Read RAW**: full Momentum recording mechanics - RAW_.sub written live to SD with
    `RAW_Data:` blocks of 512 signed samples (+HIGH / -LOW, 50 us .. 1 s, level changes only),
    RSSI-threshold gating with 10-tick low hysteresis (`-----` = record everything, -85..-40 dBm),
    view trace with 100 bars and `N spl.` sample counter, SEL = REC / Stop, then
    **Erase / Send / Save** (hold SEL = continuous repeat), saved state with **New / Send / More**
    (Decode / Rename / Delete), exit guard for unsaved captures, config with Frequency /
    Modulation / RSSI Threshold.
  - **Read weather station** (Oregon v1/v2/v3, LaCrosse, Acurite, Bresser, Ambient Weather and
    more - `components/triada_subghz/include/triada_weather.h`), **Bruteforce**, **Saved**
    (`.sub` browser/replay + analyze), **Analyzer**, **Frequency Analyzer**, **RF Spectrogram**
    (full Momentum port: 128 bins, 7 bands, per-bin SCAL calibration, heat palette),
    **RF Spectrum** (calibrated RSSI bars), **Chip status**; 290-930 MHz.
- **2.4 GHz (nRF24)**: 125-channel RPD spectrum, BLE advertising spam, **targeted jammer**
  with Momentum channel sources: **Protocol** presets (BT Classic, BLE Data, BLE Adv, Mouse 2.4G,
  Full 2.4, WiFi 2.4, Fixed CH), **WiFi** (scan APs, pick one, jam its 20 MHz band), **Activity**
  (10 s RPD sweep over channels 0..79, top-8 active channels -> "Smart Nch" or Wide; scan
  screen with live activity graph); strategy (AUTO/CW/CW_REUSE/FLOOD/NOACK_SPAM), PA level,
  data rate, dwell, random hop, burst, live hops/s, **ESB raw sniffer** (packet list + hex dump),
  **MouseJack**: promiscuous ESB scan for Microsoft / Logitech dongles + HID text injection.
- **WiFi**: credentials from `wifi.txt` on SD (UTF-8 BOM tolerated), time sync screen with live
  progress log (numeric NTP servers + pool.ntp.org, plain-HTTP Date fallback when UDP/123 is
  filtered), **Scan networks** - SEL connects to the picked AP and syncs time from it (open
  networks need no password, secured ones prompt on the QWERTY keyboard prefilled with the saved
  password; the working network is saved back to `wifi.txt`), hold SEL rescans, **Phone time
  hotspot** - open SoftAP `TriadaOS-AP` (192.168.4.1) with captive-portal page + DNS catch-all:
  join from a phone, the page submits the phone's clock to the device, deauth.
- **BLE**: device scan, BLE spam.
- **IR**: learn/save/send (NEC, NECext, Samsung32, SIRC, RC5/RC5X, RC6, RAW), Flipper `.ir`
  library on SD (`/ext/infrared/`) - selecting a saved signal transmits it immediately (hold
  SEL for the details card), **Universal remotes** (full Momentum port: TVs, Audio, Projectors,
  LEDs, Fans, ACs, Blu-ray/DVD, Monitors, Digital Signs; the 9 `.ir` databases are baked into
  the firmware, SEL on a button brute-forces every matching remote with speed modes
  Slow 0.8 s / Fast 0.3 s / Turbo (Speed row in Universal, hold SEL on the test screen to
  cycle) and pause / step / resend), IR jammer (active-high blaster LEDs, parked off in idle).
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
- **On-device keyboard**: WiFi → Edit credentials writes `wifi.txt` to the SD card without a PC; QWERTY layout (`qwe`/`QWE`/`sym`), also used for the scan-network password prompt.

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
