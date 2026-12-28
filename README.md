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
- **Sub-GHz (CC1101)**: RSSI spectrum, record/replay OOK, Flipper-compatible `.sub` files
  (315 / 433.92 / 868.3 / 915 MHz).
- **2.4 GHz (nRF24)**: 125-channel RPD spectrum, BLE advertising spam, jammer
  (BT Classic, BLE Data, BLE Adv, Mouse 2.4G, Full 2.4, WiFi 2.4, Fixed CH).
- **WiFi**: credentials from `wifi.txt` on SD, SNTP sync, network scan, deauth.
- **BLE**: device scan, BLE spam.
- **IR** (later): learn/save/send, Flipper `.ir` library on SD, IR jammer.
- Works with or without the SD card; settings live in `/ext/triadaos/settings.cfg`.

## Build

Requires ESP-IDF v5.4.1 (`ESP_IDF_DIR`, `IDF_TOOLS_PATH`). See `docs/ARCH.md`.
`tools/emulator/` contains a Win32 host emulator for the UI (no hardware needed).

## Status

Early development. See `docs/PLAN.md` (roadmap), `docs/ARCH.md` (architecture and component
contracts), `docs/PROGRESS.md` (work log).

## License

MIT — see `LICENSE`.
