#pragma once
/* triada_nrf24 - nRF24L01+ backend for TriadaOS.
 *
 * Transport-driven driver: every device access goes through the SPI/CE/delay
 * callbacks supplied by the caller (see docs/ARCH.md section 4), so the whole
 * implementation lives in triada_nrf24_core.c (pure C11, no ESP-IDF headers)
 * and is testable on the host.
 *
 * Provide:
 *   - spi_txrx(ctx, tx, rx, len): one CS-framed full-duplex transfer
 *     (CSN asserted/deasserted by the transport, never by this component).
 *   - ce_set(ctx, level):         GPIO on the E01-ML01DP5 CE pin.
 *   - delay_us(ctx, us):          required for datasheet timing (5 ms power-up,
 *     140 us RX settle, 1 ms reuse arm). If NULL, waits are skipped and
 *     timing-dependent sequences degrade.
 *   - micros(ctx):                optional monotonic microsecond clock used by
 *     the jammer/BLE-spam steppers for accurate budgeting. If NULL, an
 *     internal per-operation cost model is used instead.
 *
 * The first five fields of struct triada_nrf24 mirror triada_nrf24_transport_t
 * field-for-field; triada_nrf24_init() copies them straight over. The struct
 * is intentionally not opaque so host tests (and the UI layer) can allocate it
 * directly.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Jamming presets cover nRF channels 0..84 (2400..2484 MHz). */
#define TRIADA_NRF_CH_MAX 85u /* FULL preset = channels 0..84 */

/* ------------------------------------------------------------------ */
/* Transport (docs/ARCH.md section 4, nRF24 variant)                    */
/* ------------------------------------------------------------------ */

typedef struct {
    void* ctx;
    bool (*spi_txrx)(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len);
    void (*ce_set)(void* ctx, bool level);
    void (*delay_us)(void* ctx, uint32_t us);
    /* Optional. Monotonic us clock for accurate jammer budgeting;
     * NULL -> the driver estimates operation cost statistically. */
    uint32_t (*micros)(void* ctx);
} triada_nrf24_transport_t;

/* ------------------------------------------------------------------ */
/* Jammer configuration (docs/ARCH.md section 5.1)                      */
/* ------------------------------------------------------------------ */

typedef enum {
    TRIADA_NRF_JAM_BT_CLASSIC = 0, /* default */
    TRIADA_NRF_JAM_BLE_DATA,
    TRIADA_NRF_JAM_BLE_ADV,
    TRIADA_NRF_JAM_MOUSE,    /* 2.4G mouse/dongle/gamepad */
    TRIADA_NRF_JAM_FULL,     /* whole 2.4 GHz ISM */
    TRIADA_NRF_JAM_WIFI,
    TRIADA_NRF_JAM_FIXED_CH, /* single channel from cfg.fixed_ch */
    TRIADA_NRF_JAM_PRESET_COUNT
} triada_nrf_jam_preset_t;

typedef enum {
    TRIADA_NRF_STRAT_AUTO = 0,   /* preset default */
    TRIADA_NRF_STRAT_CW,         /* CONT_WAVE|PLL_LOCK carrier */
    TRIADA_NRF_STRAT_CW_REUSE,   /* RF24 startConstCarrier: CW + payload + REUSE_TX_PL */
    TRIADA_NRF_STRAT_FLOOD,      /* 32-byte random packets, 3-deep FIFO, CE high */
    TRIADA_NRF_STRAT_NOACK_SPAM, /* tiny 2-byte NOACK packets, FAP style */
} triada_nrf_jam_strategy_t;

typedef struct {
    triada_nrf_jam_preset_t preset;
    triada_nrf_jam_strategy_t strategy;
    uint8_t pa_level;  /* 0=-18,1=-12,2=-6,3=0 dBm */
    uint8_t data_rate; /* 0=1M,1=2M,2=250k */
    uint32_t dwell_us; /* per channel; 0 = max-speed spin */
    bool random_hop;
    uint8_t burst_count; /* flood packets per channel */
    uint8_t fixed_ch;    /* 0..84 for FIXED_CH */
} triada_nrf_jam_cfg_t;

/* ------------------------------------------------------------------ */
/* BLE advertising spam transmitted through the nRF24                   */
/* (raw GFSK, 1 Mbps, BLE access address 0x8E89BED6, adv channels       */
/*  2402/2426/2480 MHz = nRF channels 2/26/80)                          */
/* ------------------------------------------------------------------ */

typedef enum {
    TRIADA_NRF_BLESPAM_APPLE = 0,
    TRIADA_NRF_BLESPAM_SAMSUNG,
    TRIADA_NRF_BLESPAM_GOOGLE,
    TRIADA_NRF_BLESPAM_MICROSOFT,
    TRIADA_NRF_BLESPAM_RANDOM,
    TRIADA_NRF_BLESPAM_MODE_COUNT
} triada_nrf_blespam_mode_t;

/* ------------------------------------------------------------------ */
/* Device state (full struct, host tests allocate it directly)          */
/* ------------------------------------------------------------------ */

typedef struct triada_nrf24 {
    /* --- transport copy; must mirror triada_nrf24_transport_t --- */
    void* ctx;
    bool (*spi_txrx)(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len);
    void (*ce_set)(void* ctx, bool level);
    void (*delay_us)(void* ctx, uint32_t us);
    uint32_t (*micros)(void* ctx);

    /* --- driver state --- */
    bool ready;    /* triada_nrf24_probe() succeeded */
    bool ce_level; /* last level pushed through ce_set (diag readback) */
    uint8_t spectrum_rate; /* RPD scan data rate: 0=1M (default),1=2M,2=250k */

    /* --- jammer state --- */
    bool jamming;
    triada_nrf_jam_cfg_t cfg;           /* clamped copy of the active config */
    triada_nrf_jam_strategy_t strategy; /* AUTO resolved to a concrete mode */
    const uint8_t* channels;            /* active channel list */
    size_t channel_count;
    uint8_t channel_buf[TRIADA_NRF_CH_MAX]; /* storage for FULL / FIXED_CH */
    size_t ch_index;       /* sequential cursor into channels[] */
    uint8_t current_channel;
    uint32_t hops;         /* hops since start */
    uint32_t sweeps;       /* completed sequential passes (sequential mode) */
    uint32_t rng;          /* xorshift32 state for random payloads/hops */

    /* --- BLE spam state --- */
    bool spamming;
    triada_nrf_blespam_mode_t spam_mode;
    uint8_t spam_ch_idx;   /* cursor over adv channels {2,26,80} */
    uint16_t spam_counter; /* packets sent since start (payload rotation) */

    /* --- MouseJack sniffer / injection state --- */
    bool sniffing;         /* promiscuous RX active (triada_nrf_sniff_start) */
    uint8_t sniff_ch_idx;  /* cursor over ESB channels 2..84 */
    uint16_t mj_ms_seq;    /* Microsoft frame sequence counter (wraps) */
    bool mj_sync_valid;    /* mj_sync_addr holds the last synced target */
    uint8_t mj_sync_addr[5];
} triada_nrf24_t;

/* ------------------------------------------------------------------ */
/* Lifecycle / diagnostics                                              */
/* ------------------------------------------------------------------ */

/* Copy the transport into dev and reset all state. Returns false if dev or
 * the mandatory spi_txrx callback is missing. No bus traffic is generated. */
bool triada_nrf24_init(triada_nrf24_t* dev, const triada_nrf24_transport_t* t);

/* Register round-trip probe (RF_CH 0x55 then 0x2A, like the Momentum port).
 * Powers the chip up (5 ms) and leaves it powered down on return.
 * Sets dev->ready on success. */
bool triada_nrf24_probe(triada_nrf24_t* dev);

/* CE low + CONFIG=0 (power down), clears jamming/spamming flags. */
void triada_nrf24_power_down(triada_nrf24_t* dev);

/* One-line register snapshot:
 * CFG/RF/CH/STA/FIFO/OBS/RPD/AA/FEAT/AW/CE(readback). */
void triada_nrf24_diag(triada_nrf24_t* dev, char* out, size_t cap);

/* ------------------------------------------------------------------ */
/* Spectrum: RPD scan, out[i] = 0/1 for channel ch_start+i              */
/* ------------------------------------------------------------------ */

bool triada_nrf24_spectrum_scan(triada_nrf24_t* dev, uint8_t ch_start, uint8_t* out,
                                size_t count, uint16_t listen_us);

/* Addition: data rate used by spectrum_scan (0=1M default,1=2M,2=250k).
 * Values > 2 are clamped. */
void triada_nrf24_spectrum_set_rate(triada_nrf24_t* dev, uint8_t data_rate);

/* ------------------------------------------------------------------ */
/* Jammer                                                               */
/* ------------------------------------------------------------------ */

void triada_nrf_jam_defaults(triada_nrf_jam_cfg_t* cfg, triada_nrf_jam_preset_t preset);
const char* triada_nrf_jam_preset_name(triada_nrf_jam_preset_t preset);
/* NULL/0 for FULL (0..84 generated internally) and FIXED_CH (from cfg). */
const uint8_t* triada_nrf_jam_preset_channels(triada_nrf_jam_preset_t preset, size_t* count);

/* Addition: human-readable strategy name ("AUTO","CW","CW_REUSE","FLOOD",
 * "NOACK_SPAM"). */
const char* triada_nrf_jam_strategy_name(triada_nrf_jam_strategy_t strategy);

/* Configure the radio and start jamming. AUTO strategy is resolved to the
 * preset default. Returns false on invalid input or a failed SPI transfer. */
bool triada_nrf_jam_start(triada_nrf24_t* dev, const triada_nrf_jam_cfg_t* cfg);

/* Same as triada_nrf_jam_start() but jams an explicit channel list (targeted
 * jamming: scanned Wi-Fi AP band, RPD activity top channels, ...). channels[]
 * must stay valid while the jammer runs (the driver keeps the pointer).
 * Entries must be valid nRF24 channels (0..125); count is capped at 128. */
bool triada_nrf_jam_start_list(triada_nrf24_t* dev, const triada_nrf_jam_cfg_t* cfg,
                               const uint8_t* channels, size_t count);

/* Hold the bus (spi_lock) around this call; runs hops until budget_us elapsed.
 * Always performs at least one hop per call (bounded at 20000 hops). */
void triada_nrf_jam_step(triada_nrf24_t* dev, uint32_t budget_us);

/* Power down + flush (CONFIG=0, RF_SETUP=0x0E, CE low, FLUSH_TX). */
void triada_nrf_jam_stop(triada_nrf24_t* dev);

uint32_t triada_nrf_jam_hops(const triada_nrf24_t* dev);
uint8_t triada_nrf_jam_current_channel(const triada_nrf24_t* dev);

/* Addition: completed sequential sweeps since start. */
uint32_t triada_nrf_jam_sweeps(const triada_nrf24_t* dev);

/* Addition: strategy actually running (AUTO already resolved). */
triada_nrf_jam_strategy_t triada_nrf_jam_strategy(const triada_nrf24_t* dev);

/* ------------------------------------------------------------------ */
/* BLE advertising spam through the nRF24                               */
/* ------------------------------------------------------------------ */

bool triada_nrf_blespam_start(triada_nrf24_t* dev, triada_nrf_blespam_mode_t mode);
void triada_nrf_blespam_step(triada_nrf24_t* dev, uint32_t budget_us);
void triada_nrf_blespam_stop(triada_nrf24_t* dev);

/* Addition: human-readable mode name ("APPLE","SAMSUNG","GOOGLE",
 * "MICROSOFT","RANDOM"). */
const char* triada_nrf_blespam_mode_name(triada_nrf_blespam_mode_t mode);

/* ------------------------------------------------------------------ */
/* MouseJack: promiscuous ESB sniffing + HID keystroke injection        */
/* (public research technique, Bastille Research MouseJack /            */
/*  EvilMouse lineage; original implementation)                         */
/* ------------------------------------------------------------------ */

/* ESB hop range used by the sniffer (2402..2484 MHz, 2 Mbps). */
#define TRIADA_NRF_MJ_CH_MIN 2u
#define TRIADA_NRF_MJ_CH_MAX 84u

typedef enum {
    TRIADA_NRF_MJ_NONE = 0,
    TRIADA_NRF_MJ_MS_NANO,  /* Microsoft unencrypted dongle */
    TRIADA_NRF_MJ_MS_CRYPT, /* Microsoft "encrypted" dongle (XOR with address) */
    TRIADA_NRF_MJ_LOGITECH, /* Logitech Unifying dongle (plaintext keystrokes) */
} triada_nrf_mj_type_t;

/* Discovered injectable device. Fill/dedupe is done by mj_scan_poll. */
typedef struct {
    uint8_t address[5]; /* on-air address bytes as captured */
    uint8_t channel;    /* 2..84 */
    uint8_t type;       /* triada_nrf_mj_type_t */
    uint16_t hits;      /* sightings since discovery */
} triada_nrf_mj_target_t;

/* One decoded Enhanced Shockburst frame from the promiscuous sniffer. */
typedef struct {
    uint8_t channel;    /* channel the frame was captured on */
    uint8_t length;     /* ESB payload length (1..23 in 32-byte captures) */
    uint8_t payload[32];
    uint8_t address[5]; /* on-air address bytes */
    uint8_t addr_len;   /* always 5 */
    bool crc_ok;        /* always true when returned by the sniffer */
} triada_nrf_esb_packet_t;

/* Promiscuous RX bring-up: CRC off, auto-ack off, 2 Mbps, 2-byte "noise"
 * address match on pipes P0..P5, 32-byte captures, parked on channel 2. */
bool triada_nrf_sniff_start(triada_nrf24_t* dev);

/* Sweeps channels 2..84 internally across calls (>=1 channel slice per call,
 * dwell 500 us each). Returns true when one CRC-valid ESB frame was decoded
 * into *pkt (pkt->crc_ok = true), false when the budget was spent without a
 * valid capture. Requires sniff_start first. */
bool triada_nrf_sniff_poll(triada_nrf24_t* dev, triada_nrf_esb_packet_t* pkt, uint32_t budget_us);

/* Power down + flush both FIFOs, clears the sniffing flag. */
void triada_nrf_sniff_stop(triada_nrf24_t* dev);

/* "MS" (MS_NANO), "MS*" (MS_CRYPT), "LG" (LOGITECH), "?" otherwise. */
const char* triada_nrf_mj_type_name(uint8_t type);

/* MouseJack scan: sniff for budget_us (same slicing as sniff_poll) and
 * fingerprint every CRC-valid payload; new devices are appended to targets[]
 * (caller-owned array), repeats bump hits and refresh the channel. *count is
 * set to the number of valid entries. Returns false on invalid arguments or
 * when sniffing is not running; true when the budget was consumed (even with
 * zero finds). */
bool triada_nrf_mj_scan_poll(triada_nrf24_t* dev, triada_nrf_mj_target_t* targets, size_t max,
                             size_t* count, uint32_t budget_us);

/* Blocking HID keystroke injection to a scanned target: configures TX
 * (5-byte address, auto-ack off, 2 Mbps, PA max), syncs the target once
 * (Microsoft: 6 neutral frames; Logitech: wake frame), then transmits the
 * key-down and key-up frames, each repeated 5 times. */
bool triada_nrf_mj_send_key(triada_nrf24_t* dev, const triada_nrf_mj_target_t* target,
                            uint8_t modifier, uint8_t hid_usage);

/* Type ASCII text as a sequence of keystrokes ('\n' = Enter, '\t' = Tab,
 * unsupported characters are skipped). Blocking. */
bool triada_nrf_mj_inject_text(triada_nrf24_t* dev, const triada_nrf_mj_target_t* target,
                               const char* text);

/* ASCII 0x20..0x7E -> {left-shift modifier, HID keyboard usage}. Returns
 * false for characters outside the table ('\n' and '\t' are mapped by the
 * callers, not here). NULL output pointers are allowed. */
bool triada_nrf_hid_ascii(uint8_t c, uint8_t* modifier, uint8_t* usage);

/* Convert text to (modifier, usage) report pairs; returns the number of
 * reports written (capped at max). '\n'/'\t' map to Enter/Tab, unsupported
 * characters are skipped. */
size_t triada_nrf_hid_ascii_to_reports(const char* text, uint8_t* out_mod, uint8_t* out_usage,
                                       size_t max);

/* CRC16-CCITT (poly 0x1021, init 0xFFFF for ESB), MSB-first, processes the
 * low `bits` bits (1..8) of `value`. Exposed for host tests and ESB parsing. */
uint16_t triada_nrf_crc16_update(uint16_t crc, uint8_t value, uint8_t bits);

/* Decode one ESB frame from a raw promiscuous 32-byte capture. Tries the
 * buffer as-is and, failing that, realigns by shifting the whole buffer one
 * bit right (radio locked one bit early / other preamble polarity); on
 * CRC16 match fills pkt (addr, payload, length; channel untouched) and
 * returns true. */
bool triada_nrf_esb_parse(const uint8_t* raw, size_t size, triada_nrf_esb_packet_t* pkt);

#ifdef __cplusplus
}
#endif
