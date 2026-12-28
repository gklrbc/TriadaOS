# triada_subghz — CC1101 Sub-GHz backend

Backend component for the Triada CC1101 module (ESP32-S3, shared SPI2, GDO0 on
GPIO21). Implements the `triada_subghz` contract from `docs/ARCH.md` §5.2:

- transport-driven register driver + probe (PARTNUM/VERSION),
- OOK/ASK async band & frequency setup (315 / 433.92 / 868.3 / 915 MHz,
  presets adapted from Flipper `Ook270Async` / `Ook650Async`),
- RSSI spectrum scan,
- raw OOK record / replay over GDO0 using the ESP-IDF 5.4 RMT driver,
- Flipper-compatible `.sub` parse / serialize (`Princeton` and `RAW`).

`src/triada_subghz_core.c` is pure C11 (only `stdint/stdbool/stddef/string/
stdio/stdlib/ctype`) and is compiled by the MSVC host tests;
`src/triada_subghz_esp.c` contains all ESP-IDF code (RMT + GPIO).

## Hardware wiring

| Signal | Pin | Notes |
|---|---|---|
| CSN    | GPIO2 | owned by the SPI transport (`triada_board`) |
| GDO0   | GPIO21 | async data: RX = data output, TX = data input (IOCFG0 = 0x0D) |
| GDO1   | — (MISO) | stays high-impedance, not touched |
| GDO2   | not wired | never configured |

## Register settings per band

Both presets share the same async OOK frame; only the RX filter bandwidth
(`MDMCFG4`) and AGC target differ (values taken verbatim from the Flipper /
Momentum `Ook270Async` / `Ook650Async` presets):

| Register | Ook270Async | Ook650Async | Meaning |
|---|---|---|---|
| IOCFG0   | 0x0D | 0x0D | GDO0 async serial data output (RX) / input (TX) |
| FIFOTHR  | 0x47 | 0x07 | ADC_RETENTION |
| PKTCTRL0 | 0x32 | 0x32 | ASK/OOK, asynchronous, infinite length, no whitening |
| FSCTRL1  | 0x06 | 0x06 | IF = 26 MHz / 2^10 × 6 = 152.34375 kHz |
| MDMCFG1/0| 0x00 | 0x00 | channel spacing 25 kHz |
| MDMCFG2  | 0x30 | 0x30 | ASK/OOK format, no preamble/sync word |
| MDMCFG3  | 0x32 | 0x32 | data rate 3.79372 kBaud |
| MDMCFG4  | 0x67 | 0x17 | RX filter BW 270.83 kHz / 650 kHz |
| MCSM0    | 0x18 | 0x18 | autocal on IDLE→RX/TX, PO_TIMEOUT 64 cycles |
| FOCCFG   | 0x18 | 0x18 | no frequency offset compensation |
| AGCCTRL0 | 0x40 | 0x91 | low hysteresis / medium hysteresis |
| AGCCTRL1 | 0x00 | 0x00 | carrier sense disabled |
| AGCCTRL2 | 0x03 | 0x07 | MAGN_TARGET 24 dB / 42 dB (BW > 100 kHz needs 42) |
| WORCTRL  | 0xFB | 0xFB | — |
| FREND0   | 0x11 | 0x11 | PA_POWER = 1 → PATABLE[1] |
| FREND1   | 0xB6 | 0xB6 | — |
| PATABLE  | 00 C0 00 00 00 00 00 00 | same | PATABLE[1] = 0xC0 (max power) |

Band table (`triada_subghz_set_band` applies preset + default frequency):

| Band | Default | Tuning range |
|---|---|---|
| `TRIADA_SUBGHZ_BAND_315` | 315.000 MHz | 300–348 MHz |
| `TRIADA_SUBGHZ_BAND_433` | 433.920 MHz | 387–464 MHz |
| `TRIADA_SUBGHZ_BAND_868` | 868.300 MHz | 779–870 MHz |
| `TRIADA_SUBGHZ_BAND_915` | 915.000 MHz | 896–928 MHz |

Frequency registers: `FREQ2/1/0 = round(f_hz × 2^16 / 26 MHz)` (26 MHz
crystal). Reference values: 315 MHz → `0x0C1D8A`, 433.92 MHz → `0x10B071`,
868.3 MHz → `0x21656A`, 915 MHz → `0x23313B`. Step error ≤ ±199 Hz.

## SPI transport conventions

- `spi_txrx(ctx, tx, rx, len)` performs exactly one CS-framed transfer;
  CSN is owned by the transport.
- Register headers follow the datasheet: write `addr & 0x3F`, write burst
  `0x40 | addr`, read `0x80 | addr`, read burst `0xC0 | addr`. Status
  registers (0x30..0x3D, including RSSI 0x34 and MARCSTATE 0x35) are read
  with the read-burst header; the value is returned in `rx[1]` (`rx[0]` is
  the chip status byte). Strobes (SRX 0x34, STX 0x35, SIDLE 0x36, SFRX
  0x3A, SFTX 0x3B, SRES 0x30, SCAL 0x33) are single-byte headers.
- PATABLE is written as one 8-byte burst to `0x3E | 0x40`.
- Preset tables are applied as single `{addr, value}` writes terminated by
  `{0x00, 0x00}` (Flipper custom-preset layout), then the PA table burst.
- `spi_lock` / `spi_unlock` (optional) are held around preset loads,
  spectrum points and RX/TX entry so multi-transfer sequences stay atomic
  on the shared SPI2 bus.
- `delay_us` is required (settle, calibration, RSSI validity). Without it
  the core falls back to an inaccurate busy loop.

## Timing conventions (record / replay / RAW_Data)

Duration lists are microseconds with strictly alternating levels. The level
of element `i` is `first_level XOR (i & 1)`; level 0 = low (carrier off),
level 1 = high (carrier on). In practice lists captured from the air start
at the GDO0 idle level (low), i.e. `[leading_low_gap, on, off, ...]` with
`first_level = 0`.

- Record: `triada_subghz_rec_feed()` (called by the RMT RX ISR) accumulates
  same-level runs; a level change pushes the finished run into the ring.
  The first stored entry saturates at 65535 µs (leading idle); later runs
  longer than 65535 µs are split into 65535 µs chunks. Ring capacity is
  1024 entries; overflow drops new data and sticks in `rec_overflow`,
  which `triada_subghz_record_poll()` reports and clears. The trailing
  (unfinished) run is not pushed until the next level change.
- Replay: `triada_subghz_replay()` transmits `durations_us[0]` at LOW level
  (that is what record and `.sub` parsing produce), `repeats` times
  back-to-back, and returns once the last repeat finished. Durations
  > 32767 µs are split by `triada_subghz_replay_plan()` (RMT symbol limit).

## `.sub` files

Flipper/Momentum compatible, LF line endings. Princeton example:

```
Filetype: Flipper SubGhz Key File
Version: 1
Frequency: 433920000
Preset: FuriHalSubGhzPresetOok650Async
Protocol: Princeton
Bit: 24
Key: 00 00 00 00 00 95 D5 D4
TE: 400
```

RAW example (`RAW_Data` signed: positive = high, negative = low; any number
of values per line is accepted on parse, 16 per line on serialize):

```
Filetype: Flipper SubGhz RAW File
Version: 1
Frequency: 433920000
Preset: FuriHalSubGhzPresetOok650Async
Protocol: RAW
RAW_Data: -18520 400 -800 400 -800
RAW_Data: 400 -800 400 -32000
```

Parser notes: `Key:` accepts spaced bytes and bare hex; `TE:`/`Te:` both
accepted; unknown keys ignored; missing Princeton TE defaults to 400;
`Preset:` maps `FuriHalSubGhzPresetOok270Async` / `...650Async` (also
`AM270`/`AM650`), unknown presets keep Ook650 and the parse still succeeds.
Serializer emits only `Princeton` and `RAW` signals (returns 0 otherwise);
`raw_first_level` preserves files that start with a high pulse (e.g.
`RAW_Data: 250 -100 ...` round-trips exactly). Call
`triada_subghz_sub_serialize(sig, NULL, 0)` to get the required buffer size.

## RMT usage (ESP side)

- RX: `rmt_new_rx_channel` on GDO0, 1 MHz resolution (1 µs/tick), 64
  memory blocks, glitch filter 1 µs (`signal_range_min_ns = 1000`), idle
  timeout 20 ms (`signal_range_max_ns = 20000000`). Each transaction
  delivers up to 128 symbols (256 durations) into a static buffer; the
  done-callback pushes durations into the device ring and `record_poll`
  re-arms the next transaction. Poll every 10–20 ms; a level lasting
  longer than 20 ms ends a transaction and the remainder of the gap is
  captured after the re-arm (long gaps may be split into two low entries —
  functionally identical for replay).
- TX: `rmt_new_tx_channel` on the same pin (never enabled at the same time
  as RX — channels are created lazily per session and deleted/enabled
  around use). Sequence per `triada_subghz_replay()`: claim pin → 2 ms low
  prime frame → (core strobes STX; autocal ~1 ms finishes under the prime)
  → waveform frames via copy encoder → wait → SIDLE → release pin.
- `triada_subghz_esp_attach(dev, gdo0_gpio)` wires everything;
  `-1` selects `TRIADA_SUBGHZ_GDO0_GPIO` (21). `triada_subghz_esp_detach()`
  releases channels and resets the pin.

## Integration notes

- CMake: `REQUIRES esp_driver_rmt esp_driver_gpio` (stock IDF 5.4.1
  components, no Kconfig options needed).
- Typical app flow:
  1. `triada_subghz_init(&dev, &transport)` → `triada_subghz_probe(&dev)`
     (expect `version == 0x14`) → `triada_subghz_esp_attach(&dev, -1)`.
  2. Spectrum: `triada_subghz_set_band()` (or `set_frequency`), then
     `triada_subghz_spectrum_scan(lo, hi, step, points, count)`; one point
     costs ~`settle_us` (default 1000) + SPI time.
  3. Read/record: `triada_subghz_record_start(dev, freq_hz)`, then poll;
     store `(dev.rec_first_level, durations)`; `record_stop()`.
  4. Save/load `.sub` with `sub_parse`/`sub_serialize` + `signal_free`.
  5. Replay a parsed `.sub`: for RAW signals call `replay()` only when
     `raw_first_level == 0` (recording and parsing normally guarantee it);
     otherwise prepend a 0 µs low entry or add an `esp_tx_run`-level hook
     with `first_level = 1`.
- Limitations: record/replay and spectrum require the ESP hooks (host
  tests cover the pure logic only); RX capture is asynchronous/lossy under
  continuous dense traffic beyond ~25 ms per poll interval (overflow flag);
  only OOK/ASK async is supported (no 2-FSK presets, no FIFO packet mode);
  max replay size is 65535 planned pulses per call.
