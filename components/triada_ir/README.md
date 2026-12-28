# triada_ir — IR backend (TriadaOS)

Flipper-compatible IR library for the Triada handheld (ESP32-S3): `.ir` file
parse/serialize, protocol encoders/decoders, ESP-IDF 5.4 RMT TX/RX and an IR
jammer. Pure logic lives in `src/triada_ir_core.c` (host-testable, no ESP-IDF
includes); the RMT port lives in `src/triada_ir_esp.c`.

## Pins & RMT resources

| Function | Pin | RMT |
|---|---|---|
| Transmit / jammer | **GPIO17** | 1 TX channel, 1 MHz resolution, created lazily |
| Receive | **GPIO18** | 1 RX channel, 1 MHz resolution, while `rx_start()`'d |

ESP32-S3 exposes 8 RMT channels allocated dynamically by the driver; this
component uses at most 3 concurrently (TX + RX + jammer). The jammer owns
GPIO17 while running — `triada_ir_tx_send()` fails during jamming (and the
TX channel is recreated on demand afterwards).

`REQUIRES: esp_driver_rmt esp_driver_gpio` (FreeRTOS headers come from the
common component requirements).

## Flipper `.ir` format

```text
Filetype: IR signals file
Version: 1
#
name: Power
type: parsed
protocol: NEC
address: 04 00 00 00
command: 08 00 00 00
#
name: RawSignal
type: raw
frequency: 38000
duty_cycle: 0.330000
data: 9000 4500 560 560 560 1690 40000
```

- `address` / `command`: 32-bit values as 4 hex bytes, **little-endian**
  (LSB first), space separated.
- `data`: raw mark/space timings in µs, starting with a mark.
- Unknown protocols (Kaseikyo, RCA, Pioneer, …) are skipped gracefully on
  parse (optionally counted via `triada_ir_file_parse_ex`).
- `data` values above 65535 µs (large gaps in Flipper dumps) are clamped —
  timings are stored as `uint16_t`.
- The serializer writes Flipper-identical text (uppercase hex bytes,
  `duty_cycle` with 6 decimals, `#` separators, header first).

Protocol names accepted on parse: `NEC`, `NECext`, `Samsung32`, `SIRC`,
`SIRC15`, `SIRC20`, `RC5`, `RC5X`, `RC6`, plus the alias `Sony` (= SIRC).
Serialized names are the Flipper-canonical ones (12-bit Sony is written as
`SIRC`, exactly like Flipper files).

## Protocol timing summary

All timings in µs; lists are mark-first and alternate. Tolerance on decode:
±25 % per pulse.

| Protocol | Leader | Bit 0 | Bit 1 | Payload (LSB first) | Stop | Trailer | Carrier |
|---|---|---|---|---|---|---|---|
| NEC      | 9000/4500 | 560/560 | 560/1690 | addr8, ~addr8, cmd8, ~cmd8 (32 b) | 560 | 40000 | 38 kHz |
| NECext   | 9000/4500 | 560/560 | 560/1690 | addr16, cmd16 (32 b)              | 560 | 40000 | 38 kHz |
| Samsung32| 4500/4500 | 550/550 | 550/1650 | addr8, addr8, cmd8, ~cmd8 (32 b)  | 550 | 46000 | 38 kHz |
| SIRC     | 2400/600  | 600/600 | 600/1200 | cmd7, addr5 (12 b)                | —   | pad to 45000 period | 40 kHz |
| SIRC15   | 2400/600  | 600/600 | 600/1200 | cmd7, addr8 (15 b)                | —   | pad to 45000 | 40 kHz |
| SIRC20   | 2400/600  | 600/600 | 600/1200 | cmd7, addr13 (20 b)               | —   | pad to 45000 | 40 kHz |
| RC5      | none      | Manchester T=888: bit0 = mark+space, bit1 = space+mark | — | S1=1, S2=1, toggle, addr5 MSB, cmd6 MSB (14 b) | — | trailing space omitted | 36 kHz |
| RC5X     | none      | as RC5 with S2=0 (6-bit command like Flipper) | — | 14 b | — | — | 36 kHz |
| RC6      | 2666/889 (6T/2T) | Manchester T=444: bit0 = space+mark, bit1 = mark+space | — | start=1, mode=000, toggle (2T quants), addr8 MSB, cmd8 MSB (21 b) | — | trailing space omitted | 36 kHz |

Notes:
- RC5 and RC6 use **opposite** Manchester conventions (this matches Flipper:
  RC5 data bits are inverted before encoding, RC6 are not). Frames start
  mid-quant for RC5 (leading space of S1 merges with the gap), which is why
  RC5 decoded lists begin with the S1 mark.
- `triada_ir_encode` emits one message + trailer; repeats are identical full
  frames (real remotes keep the RC5/RC6 toggle constant while a key is held).
  SIRC wants ≥3 repeats (`triada_ir_protocol_repeat_min`).
- The RC5/RC6 toggle bit is 0 for a single `triada_ir_encode` frame.

## Decode behaviour

`triada_ir_decode` tries NEC (→ NEC or NECext by inverse-byte check),
Samsung32 (requires addr1==addr2 and cmd==~cmd), SIRC 12/15/20, RC5/RC5X and
RC6, returning the first match as a PARSED signal. Anything else becomes RAW
(timings copied, protocol "RAW"). Frames longer than the supported variants
(e.g. NEC42) are rejected rather than mis-decoded, so they fall through to
RAW. NEC repeat bursts (9000/2250/560) also decode as RAW.

## RMT notes

- **TX**: `rmt_new_tx_channel` (1 MHz, 64-symbol block) + copy encoder +
  `rmt_apply_carrier` (36–40 kHz, duty 0.33). Symbols are
  `{1, mark, 0, space}` pairs at 1 tick = 1 µs; durations > 32767 µs are split
  across same-level half-words. Transmission blocks
  (`flags.wait_for_tx_done`), output idles low (`eot_level = 0`).
- **RX**: `rmt_new_rx_channel` + one-shot `rmt_receive` with a 25 ms idle
  threshold (frame terminator) and ~2 µs HW glitch filter. The receive-done
  ISR copies durations into a staging buffer; `triada_ir_rx_poll` applies the
  <50 µs glitch filter (merged into the preceding duration), returns the
  mark/space list and re-arms the receiver. The latest frame wins; unconsumed
  frames raise the overflow flag — poll at ≥10 Hz.
- **Jammer**: TX channel on GPIO17 + carrier, `rmt_transmit` with
  `loop_count = -1` (infinite loop, ESP32-S3 supports TX loopcount).
  `modulated = false` → continuous carrier (all-mark symbols);
  `modulated = true` → deterministic pseudo-random on/off gating
  (150–850 µs bursts).

## Integration notes

- Single-task use (UI task); no internal locking on TX/jammer.
- RAW replay: `triada_ir_encode` copies a RAW signal's timings, then
  `triada_ir_tx_send(list, count, sig->frequency, sig->duty_cycle)`.
- Learn flow: `rx_start` → `rx_poll` → `rx_stop` → `triada_ir_decode` →
  (optional) `triada_ir_file_serialize` to SD.
- Self-test (IR loopback): start the jammer (modulated) and expect pulses on
  the RX pin, or TX a NEC frame towards the RX photodiode if the board
  reflects light; both paths are covered by the RMT code above.
- `frequency` is `uint16_t` Hz (36000/38000/40000 fit fine).

## Limitations

- NEC42/NEC42ext, Kaseikyo, RCA, Pioneer are not decoded (→ RAW; file entries
  with those protocols are skipped on parse).
- NEC repeat frames are not decoded or encoded (repeats are full frames).
- RC5X: 13-bit frames only, like Flipper; the true 7th command bit carried by
  the 14th wire bit is not recovered.
- Samsung36-style frames (addr1 != addr2) decode as RAW.
- Timings are `uint16_t`: gaps > 65535 µs are clamped on parse and RX.

## Host tests

`tests/triada_ir/run_tests.bat` builds `test_ir_core.c` +
`src/triada_ir_core.c` with MSVC (`cl /std:c11 /W4`) and runs parse /
serialize round-trips, exact NEC timing vectors, encode→decode round-trips
for all protocols, jittered decode, RAW fallback and invalid-input handling.
