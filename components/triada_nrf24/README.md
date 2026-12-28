# triada_nrf24 — nRF24L01+ backend (jammer, spectrum, BLE spam)

Transport-driven driver for the Triada handheld's Ebyte E01-ML01DP5 (nRF24L01+,
CSN 10 / CE 3, shared SPI2: SCK 12, MOSI 11, MISO 13). The whole component is
one pure-C11 file (`src/triada_nrf24_core.c`) that talks to the radio only
through the callbacks in `triada_nrf24_transport_t`, so it builds inside
ESP-IDF and on the host (see `tests/triada_nrf24/`, 557 checks, MSVC `/W4`
clean). No UI, no ESP-IDF headers, no RTOS objects.

## 1. Public API (docs/ARCH.md §5.1)

Exactly as contracted, plus the additions marked **[+]**:

- `triada_nrf24_init / probe / power_down / diag`
- `triada_nrf24_spectrum_scan` **[+] `triada_nrf24_spectrum_set_rate`**
- `triada_nrf_jam_defaults / preset_name / preset_channels / start / step / stop`
- **[+] `triada_nrf_jam_strategy_name`**, **[+] `triada_nrf_jam_sweeps`**,
  **[+] `triada_nrf_jam_strategy`** (getter for the AUTO-resolved strategy)
- `triada_nrf_blespam_start / step / stop` **[+] `triada_nrf_blespam_mode_name`**

Additions to the transport struct (allowed by §5.1, appended at the end so
existing initializers keep working):

```c
uint32_t (*micros)(void* ctx);  /* optional monotonic us clock */
```

`struct triada_nrf24` is fully defined in the header (its first five fields
mirror the transport; `init()` memcpy-copies them), so host tests and the UI
can allocate it directly.

## 2. Transport contract

```c
typedef struct {
    void* ctx;
    bool (*spi_txrx)(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len);
    void (*ce_set)(void* ctx, bool level);
    void (*delay_us)(void* ctx, uint32_t us);
    uint32_t (*micros)(void* ctx); /* optional */
} triada_nrf24_transport_t;
```

- `spi_txrx` = one CS-framed full-duplex transfer (transport owns CSN and the
  SPI2 bus lock). Register write = `{0x20|reg, val}`; read = `{reg, 0xFF}` →
  answer in `rx[1]`; commands are 1-byte transfers; payload/address writes are
  one multi-byte transfer.
- `delay_us` is **required in practice**: the sequences below depend on
  datasheet timing (5 ms power-up, 1 ms reuse arm, 140 µs RX settle, 60 µs
  FIFO drains). If it is NULL the waits are skipped and timing degrades.
- `micros` feeds the jammer/BLE-spam steppers for accurate budgets. If NULL,
  each hop is costed statistically (see §6).
- For maximum hop rate, wrap `step()` calls in `spi_lock()/spi_unlock()` and
  keep the SPI clock high; a hop is a single 2-byte RF_CH write.

## 3. Register sequences implemented

Encoding used everywhere: `pa_level 0..3 → RF_PWR 0..3` (`(pa&3)<<1`),
`data_rate 0/1/2 → RF_DR bits 0x00/0x08(RF_DR_HIGH, 2 Mbps)/0x20(RF_DR_LOW,
250 kbps)`. `STATUS=0x70` = write 1s to clear RX_DR|TX_DS|MAX_RT.

### CW (datasheet continuous carrier)
```
CE low; CONFIG=0x02; delay 5000us; EN_AA=0; RF_CH=ch;
RF_SETUP = 0x80|0x10 | rate_bits | pa<<1;            (0x9E at 2M/PAmax)
CE high
```
Hop (`jam_step`): `RF_CH=ch` (2-byte transfer, PLL re-locks ~130 us) + dwell.

### CW_REUSE (RF24 `startConstCarrier` style)
```
CE low; CONFIG=0x02; delay 5000us; EN_AA=0; SETUP_RETR=0;
RF_CH=ch; RF_SETUP = 0x80|0x10|rate|pa<<1|0x01;      (0x9F at 2M/PAmax)
TX_ADDR=FF FF FF FF FF; FLUSH_TX; STATUS=0x70;
W_TX_PAYLOAD = 32 x 0xFF; RF_CH=ch;
CE high; delay 1000us; CE low; STATUS=0x10 (clear MAX_RT); REUSE_TX_PL; CE high
```
With CONT_WAVE + REUSE_TX_PL the chip ignores CE low — only PWR_UP=0 stops it,
which is why `stop()` writes CONFIG first. Hop = RF_CH write + dwell, same as CW.

### FLOOD (32-byte random packets, 3-deep FIFO)
Bring-up:
```
CE low; CONFIG=0x02; delay 5000us; EN_AA=0; SETUP_RETR=0; SETUP_AW=1 (3-byte);
EN_RXADDR=0x01; RF_SETUP = rate|pa<<1 (no CW/PLL bits); DYNPD=0; FEATURE=0;
TX_ADDR=RX_ADDR_P0 = E7 E7 E7; RX_PW_P0=32; STATUS=0x70; FLUSH_TX; RF_CH=ch
```
Per-channel hop (CE left LOW by bring-up):
```
CE low; FLUSH_TX; RF_CH=ch; STATUS=0x70; CE high;
push burst_count random 32-byte payloads (W_TX_PAYLOAD, 33-byte transfer);
  before each push: if FIFO_STATUS bit5 (TX_FULL) -> delay 60us (frame drain);
delay 180us (burst tail radiates); CE low
```

### NOACK_SPAM (FAP style, 2-byte illegal address)
Bring-up:
```
CE low; CONFIG=0x00; STATUS=0x70; EN_AA=0; DYNPD=0x3F; FEATURE=0x05 (EN_DPL|EN_DYN_ACK);
FLUSH_TX; FLUSH_RX; SETUP_AW=0 (illegal value -> 2-byte address);
TX_ADDR=RX_ADDR_P0 = FF FF; RF_CH=ch; RF_SETUP = rate|pa<<1; CONFIG=0x02; CE high
```
Hop: `RF_CH=ch`, then one 3-byte transfer `{W_TX_PAYLOAD_NOACK(0xB0), 0xFF,
0xFF}`. CE stays HIGH for the whole run.

### stop (all strategies + BLE spam)
```
CONFIG=0x00; RF_SETUP=0x0E; CE low; FLUSH_TX
```

### RPD spectrum scan (`triada_nrf24_spectrum_scan`)
```
CE low; CONFIG=0x03 (PWR_UP|PRIM_RX, CRC off); EN_AA=0; RF_SETUP=rate bits (default 1 Mbps)
per channel: CE low; RF_CH=ch; CE high; delay listen_us (clamped >= 140);
             CE low; RPD (reg 0x09) & 1 -> out[i]
end: CONFIG=0x00
```
`count` is clamped so `ch_start+count-1 <= 125`. Use `listen_us >= 500` and
average several sweeps for a stable 125-column display; the RPD bit only means
"carrier detected in the current channel band since it was set".

## 4. Presets, channels, AUTO defaults

| Preset | Channels | Count | AUTO strategy | AUTO dwell |
|---|---|---|---|---|
| BT_CLASSIC (default) | `{32,34,46,48,50,52,0,1,2,4,6,8,22,24,26,28,30,74,76,78,80,82,84,86}` (FAP/huuck "broken" list) | 24 | CW_REUSE | 0 (spin) |
| BLE_DATA | even 2..80 | 40 | CW_REUSE | 0 |
| BLE_ADV | `{2,26,80}` (2402/2426/2480 MHz) | 3 | NOACK_SPAM | 0 |
| MOUSE | even 2..80 | 40 | CW_REUSE | 0 |
| FULL | 0..84 sequential (generated) | 85 | CW_REUSE | 0 |
| WIFI | `{12,17,22,27,32,37,42,47,52,57,62,67,72}` (WiFi ch 1..13 centers) | 13 | CW_REUSE | 0 |
| FIXED_CH | `cfg.fixed_ch` clamped 0..84 | 1 | CW_REUSE | 0 |

`triada_nrf_jam_preset_channels()` returns NULL/0 for FULL and FIXED_CH
(FULL expands into `dev->channel_buf` at start; FIXED_CH takes the cfg byte).
Other AUTO defaults: `pa_level=3 (0 dBm)`, `data_rate=1 (2 Mbps)`,
`burst_count=6`, `random_hop=false`, `fixed_ch=37`.

Explicit strategies override AUTO for any preset (e.g. BLE_ADV + FLOOD is
legal). Invalid cfg fields are clamped on `jam_start` (preset→BT_CLASSIC,
strategy>AUTO→AUTO, pa>3→3, rate>2→1, burst 0→6 / >32→32, fixed_ch>84→84).

Dwell 0 = max-speed "spin" (broadband smear: at ~29 us/hop the synthesizer
never fully settles, which jams wide but weakly). Any nonzero dwell parks the
carrier ≥130 us per channel — that is what actually kills BT AFH and fixed-
channel dongles. Random hop uses an internal xorshift32 (seeded per start,
never `rand()`); sequential sweeps are counted in `triada_nrf_jam_sweeps()`
(random-hop mode reports 0; single-channel FIXED reports 0).

## 5. BLE advertising spam through the nRF24

The nRF24 is set up to emit raw GFSK at BLE parameters:

```
CE low; CONFIG=0x00; STATUS=0x70; EN_AA=0; DYNPD=0x3F; FEATURE=0x05;
FLUSH_TX; FLUSH_RX; SETUP_AW=2 (4-byte address);
TX_ADDR=RX_ADDR_P0 = D6 BE 89 8E      (BLE access address 0x8E89BED6, LSB first)
RF_CH=2; RF_SETUP=0x06 (1 Mbps, PA max); CONFIG=0x02; CE high
```

`step()` cycles adv channels 2 → 26 → 80 (one RF_CH write each) and pushes one
`W_TX_PAYLOAD_NOACK` frame per packet:

```
[0]     0x42          PDU header: ADV_NONCONN_IND (type 0x02) | TxAdd=1 (random AdvA)
[1]     6 + len(AdvData)  BLE PDU length
[2..7]  AdvA          6-byte static-random address; transmitted LSB first, so the
                      0b11xxxxxx static marker sits in byte [7]
[8..]   AdvData       manufacturer payload, max 24 bytes (2+6+24 = 32 = FIFO max)
```

AdvData tables (compact Marauder layouts, from Momentum's `ble_spam` set):

| Mode | AdvData (bytes) | Content |
|---|---|---|
| APPLE | 21 | `14 FF 4C 00 07 0F 00 <id_hi> <id_lo> AC 90 85 75 94 65 <rnd x5> 00` — Apple Continuity ProximityPair popup; id rotates 0x0220 AirPods, 0x0F20 AirPods 2, 0x1320 AirPods 3, 0x1420 AirPods Pro 2, 0x0E20 AirPods Pro, 0x0A20 AirPods Max, 0x0055 AirTag, Beats… (15 ids) |
| SAMSUNG | 15 | `0E FF 75 00 01 00 02 00 01 01 FF 00 00 43 <model>` — Easy Setup watch popup; 26 model ids (Watch4..Watch7/Ultra) |
| GOOGLE | 14 | `03 03 2C FE 06 16 2C FE <m2> <m1> <m0> 02 0A <tx>` — FastPair (service UUID 0xFE2C); 16 model ids, tx power random −100..+19 |
| MICROSOFT | 7+name | `<len=6+n> FF 06 00 03 00 80 <name>` — SwiftPair beacon; 16 short names ("DLL Missing", "Free VPN", "Virus.exe", "RoboVac 3000", …) capped at 17 chars to fit 24 bytes |
| RANDOM | ≤24 | one of the four builders per packet, with random ids/bytes |

Frame sizes (nRF payload): APPLE 29, SAMSUNG 23, GOOGLE 22, MICROSOFT ≤ 26,
RANDOM ≤ 32. Pacing: ~260 us per ~29-byte frame at 1 Mbps (the FIFO-full check
waits 260 us when the TX FIFO is full). Phones see popups from the nRF's
omnidirectional burst despite the missing BLE CRC24 (the nRF24 cannot compute
it; CRC is off) — visibility is probabilistic and range-limited; document it
as such in the UI. `blespam_stop()` runs the standard stop sequence.

## 6. Budgeted stepping (`jam_step` / `blespam_step`)

Both steppers loop "hop + budget check" until `budget_us` is spent, always
perform at least one hop per call and hard-stop at 20000 hops:

- with `micros()`: stop when `micros() - start >= budget_us` (exact);
- without: statistical cost per hop = `20 us + dwell_us`, FLOOD adds
  `240 + 30 * burst_count`; BLE spam costs `60 + 8*payload_len` (on-air time
  at 1 Mbps). Deterministic, testable, accurate to a few %.

UI usage: call `triada_nrf_jam_step(dev, 20000..50000)` from a high-priority
task while holding the SPI bus lock (`spi_lock/spi_unlock`), then feed
`hops/sweeps/current_channel` to the display. `jam_hops()` is monotonic per
run and reset by `jam_start`.

## 7. Integration notes

- `CMakeLists.txt`: `idf_component_register(SRCS "src/triada_nrf24_core.c"
  INCLUDE_DIRS "include")`. The board component owns SPI2; main wires the
  transport and passes it to `init()`. Typical `REQUIRES`: nothing beyond the
  IDF components used by the board (this component has none); a UI component
  would `PRIVATE_REQUIRE triada_nrf24`.
- Pins (from `docs/ARCH.md`): CSN GPIO10, CE GPIO3, shared SPI2 at SCK 12 /
  MOSI 11 / MISO 13. IRQ is not routed — everything is polling/timed, there is
  no interrupt-driven path by design.
- `triada_nrf24_probe()` performs the RF_CH 0x55 → 0x2A register round-trip
  after a 5 ms power-up (matches the Momentum port's bring-up) and leaves the
  chip powered down. Use it in the self-test; `diag()` gives one line:
  `CFG=.. RF=.. CH=.. STA=.. FIFO=.. OBS=.. RPD=.. AA=.. FEAT=.. AW=.. CE=..`
  (CE is the driver's own tracked level — the transport exposes no readback).
- Timing assumptions: `delay_us` honors requested microseconds reasonably
  (esp_rom_delay_us-level accuracy is fine); SPI clock ≥ 4 MHz recommended so a
  2-byte register write stays well under the 20 us hop estimate; `micros()`
  should be monotonic within the budget horizon (esp_timer is fine).
- Physics honesty: one nRF24 cannot notch a 79 MHz hopping target perfectly.
  CW_REUSE with a fast sequential sweep is the strongest generic mode; FLOOD
  with 250 kbps payloads blocks the widest time slices; NOACK_SPAM gives the
  highest hop/packet rate on few channels (BLE adv). Expect degraded-not-dead
  victims on BT AFH; fixed-channel devices (mice, dongles, FPV) are reliably
  blacked out. Channel 86 in the BT list is outside the 0..84 "jam range" used
  by FULL/FIXED but is a legal nRF24 channel (0..125).
- Limitations: no RX/sniffer path in this component (MouseJacker/sniffer are
  future work per PLAN.md); BLE spam has no CRC24; `delay_us==NULL` degrades
  all timed sequences; `micros()==NULL` makes budgets approximate; the
  spectrum scan is slow by design (140+ us per channel, radio off-limits while
  running).

## 8. Host tests

`tests/triada_nrf24/run_tests.bat` builds with MSVC `/std:c11 /W4` and runs a
fake transport (in-memory register file, live FIFO_STATUS model, 3-deep TX
FIFO that drains in real time, CE history, structured SPI/delay log, fake
microsecond clock). Coverage: probe (+failure paths), every preset's channel
list/count, jam defaults and AUTO resolution, exact CW/CW_REUSE/FLOOD/
NOACK_SPAM start sequences, per-hop sequences and CE patterns, budget
accounting (micros and estimate paths, 1-hop minimum, 20000-hop cap),
sequential sweep counting, deterministic random hop, RPD scan (values, clamps,
per-channel CE pattern), BLE spam start sequence + exact payload bytes for all
modes + budget, stop/power-down, diag string, NULL-argument safety.
