#pragma once
/* triada_subghz - CC1101 Sub-GHz backend for TriadaOS.
 *
 * Transport-driven CC1101 driver (see docs/ARCH.md sections 4 and 5.2):
 * every register access goes through the SPI/delay callbacks supplied by the
 * caller, so the register/probe/band/spectrum logic lives in
 * triada_subghz_core.c (pure C11, no ESP-IDF headers) and is testable on the
 * host. The ESP-IDF part (src/triada_subghz_esp.c) only owns the GDO0 pin:
 * it captures async OOK data with an RMT RX channel and transmits raw OOK
 * timings with an RMT TX channel, and installs its hooks through
 * triada_subghz_esp_attach().
 *
 * Transport contract:
 *   - spi_txrx(ctx, tx, rx, len): one CS-framed full-duplex transfer. The
 *     transport raises/lowers CC1101 CSN around the frame; this component
 *     never touches CS. CC1101 SPI headers follow the datasheet:
 *       write single: addr & 0x3F          write burst: 0x40 | (addr & 0x3F)
 *       read single:  0x80 | (addr & 0x3F) read burst:  0xC0 | (addr & 0x3F)
 *     Status registers (0x30..0x3D) are read with the read-burst header
 *     (0xC0 | addr); the value comes back in rx[1] (rx[0] is the chip
 *     status byte). Strobes are sent as a 1-byte header 0x30..0x3D.
 *   - delay_us(ctx, us): required for settling/calibration timing. If NULL,
 *     a rough busy-wait fallback is used and timing degrades.
 *   - spi_lock/spi_unlock: optional bus hold around multi-transfer
 *     sequences (preset load, spectrum point, RX/TX entry).
 *
 * Timing convention (record/replay and .sub RAW_Data):
 *   Duration lists are microseconds with strictly alternating levels. The
 *   level of element i is: first_level XOR (i & 1), where level 0 = "low"
 *   (carrier off) and level 1 = "high" (carrier on). Recording starts at
 *   the GDO0 idle level (low for OOK async RX), so captured lists normally
 *   have first_level = 0: [low_gap, on, off, on, ...]. Flipper .sub files
 *   encode the same information as signed RAW_Data (positive = high,
 *   negative = low); triada_subghz_sub_parse()/serialize() convert both
 *   directions, including files that start with a high pulse.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 26 MHz crystal on the Triada CC1101 module (docs/ARCH.md section 1). */
#define TRIADA_SUBGHZ_XTAL_HZ 26000000u

/* Default GDO0 pin (CC1101 async data; docs/ARCH.md section 1).
 * Overridable via triada_subghz_esp_attach(). */
#define TRIADA_SUBGHZ_GDO0_GPIO 21

/* Duration/ring limits. */
#define TRIADA_SUBGHZ_REC_RING_CAP 1024u  /* record ring entries (uint16_t us) */
#define TRIADA_SUBGHZ_RAW_MAX 1000000u    /* max RAW_Data values per .sub file */

/* ------------------------------------------------------------------ */
/* Types (docs/ARCH.md section 5.2)                                     */
/* ------------------------------------------------------------------ */

typedef enum {
    TRIADA_SUBGHZ_BAND_315 = 0,
    TRIADA_SUBGHZ_BAND_433,
    TRIADA_SUBGHZ_BAND_868,
    TRIADA_SUBGHZ_BAND_915,
    TRIADA_SUBGHZ_BAND_COUNT
} triada_subghz_band_t;

/* Radio presets, Flipper-compatible (.sub "Preset:" names). */
typedef enum {
    TRIADA_SUBGHZ_PRESET_OOK_270_ASYNC = 0, /* FuriHalSubGhzPresetOok270Async */
    TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC,     /* FuriHalSubGhzPresetOok650Async */
    TRIADA_SUBGHZ_PRESET_COUNT
} triada_subghz_preset_t;

typedef struct {
    void* ctx;
    bool (*spi_txrx)(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len);
    void (*delay_us)(void* ctx, uint32_t us);
    /* Additions (docs/ARCH.md section 4 generic transport; both optional). */
    bool (*spi_lock)(void* ctx);
    void (*spi_unlock)(void* ctx);
} triada_subghz_transport_t;

/* One replay element: a level held for duration_us (1..32767 us; the limit
 * matches the RMT symbol duration field at 1 us resolution). */
typedef struct {
    uint8_t level;       /* 0 = carrier off (GDO0 low), 1 = carrier on */
    uint16_t duration_us;
} triada_subghz_pulse_t;

/* Flipper .sub signal (first signal of a file). */
typedef struct {
    char path[128];      /* source file path (filled by the caller) */
    char protocol[24];   /* "Princeton", "RAW", ... */
    uint32_t frequency;  /* Hz */
    uint32_t key;        /* Princeton/static key (low bits of the file key) */
    uint8_t bit;         /* bit count, e.g. 24 */
    uint16_t te;         /* transmission element, us */
    bool raw;            /* true = RAW signal */
    uint16_t* raw_data;  /* durations (us), alternating levels */
    size_t raw_count;
    /* Additions: */
    uint8_t preset;          /* triada_subghz_preset_t */
    uint8_t raw_first_level; /* level of raw_data[0]: 0 = low, 1 = high */
} triada_subghz_signal_t;

/* Device state. Full struct (not opaque) so host tests and the UI layer can
 * allocate it directly; the first five fields mirror the transport. */
typedef struct triada_subghz {
    /* --- transport copy; must mirror triada_subghz_transport_t --- */
    void* ctx;
    bool (*spi_txrx)(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len);
    void (*delay_us)(void* ctx, uint32_t us);
    bool (*spi_lock)(void* ctx);
    void (*spi_unlock)(void* ctx);

    /* --- driver state --- */
    bool ready;                       /* triada_subghz_probe() succeeded */
    uint8_t version;                  /* CC1101 VERSION (0x14 expected) */
    uint8_t partnum;                  /* CC1101 PARTNUM (0x00 expected) */
    triada_subghz_preset_t preset;    /* active register preset */
    triada_subghz_band_t band;        /* last band passed to set_band() */
    uint32_t freq_hz;                 /* requested frequency */
    uint32_t settle_us;               /* spectrum settle per point (default 1000) */

    /* --- record state --- */
    bool recording;
    bool rec_overflow;                /* sticky, reported/cleared by record_poll */
    uint8_t rec_first_level;          /* level of the first captured duration */
    /* SPSC ring: producer = RMT RX ISR (rec_feed), consumer = record_poll
     * (rec_drain). head is written only by the producer, tail only by the
     * consumer, both 32-bit -> lock-free on ESP32-S3. */
    uint16_t rec_ring[TRIADA_SUBGHZ_REC_RING_CAP];
    volatile uint32_t rec_head;
    volatile uint32_t rec_tail;
    /* Producer-side run accumulator (only the ISR touches these while
     * recording; reset by the task before RX is started). */
    bool rec_run_active;
    uint8_t rec_run_level;
    uint32_t rec_run_us;
    bool rec_pushed;                  /* first duration already stored */

    /* --- ESP hooks, installed by triada_subghz_esp_attach() (may be NULL,
     * e.g. in host tests; record/replay then report failure instead) --- */
    bool (*esp_rx_start)(struct triada_subghz* dev); /* claim GDO0 for RX + arm RMT */
    void (*esp_rx_stop)(struct triada_subghz* dev);  /* release GDO0 from RX */
    void (*esp_rx_poll)(struct triada_subghz* dev);  /* re-arm RMT receive if the
                                                      * last transaction finished */
    bool (*esp_tx_begin)(struct triada_subghz* dev); /* claim GDO0 for TX (idle low) */
    bool (*esp_tx_run)(struct triada_subghz* dev, const uint16_t* durations_us,
                       size_t count, uint8_t first_level, uint8_t repeats);
    void (*esp_tx_end)(struct triada_subghz* dev);   /* release GDO0 from TX */
} triada_subghz_t;

/* ------------------------------------------------------------------ */
/* Lifecycle / diagnostics                                              */
/* ------------------------------------------------------------------ */

/* Copy the transport into dev and reset all state (no bus traffic).
 * Defaults: Ook650Async preset, 433.92 MHz band, 1000 us spectrum settle.
 * Returns false if dev or the mandatory spi_txrx callback is missing. */
bool triada_subghz_init(triada_subghz_t* dev, const triada_subghz_transport_t* t);

/* Probe the chip: SIDLE, then read PARTNUM/VERSION status registers.
 * ready is set when the answer is plausible (version != 0x00/0xFF;
 * 0x14 is the expected CC1101 value). */
bool triada_subghz_probe(triada_subghz_t* dev);

/* Fresh read of the VERSION status register (0x31); returns 0 on failure. */
uint8_t triada_subghz_version(triada_subghz_t* dev);

/* Hard reset (SIDLE + SRES strobe), then re-apply the current preset and
 * frequency. Does not require a prior successful probe. */
bool triada_subghz_reset(triada_subghz_t* dev);

/* One-line register snapshot:
 * "CC1101 ver=0x14 part=0x00 freq=433920000Hz preset=Ook650 state=RX rssi=-45dBm". */
void triada_subghz_diag(triada_subghz_t* dev, char* out, size_t cap);

/* ------------------------------------------------------------------ */
/* Bands, presets, frequency                                            */
/* ------------------------------------------------------------------ */

/* Band metadata: center frequency and supported tuning range (Hz). */
uint32_t triada_subghz_band_center_hz(triada_subghz_band_t band);
void triada_subghz_band_range_hz(triada_subghz_band_t band, uint32_t* lo_hz, uint32_t* hi_hz);
const char* triada_subghz_band_name(triada_subghz_band_t band);

/* Preset name mapping for .sub files ("FuriHalSubGhzPresetOok650Async",
 * "FuriHalSubGhzPresetOok270Async"; from_name also accepts "AM650"/"AM270").
 * preset_from_name returns false for unknown names. */
const char* triada_subghz_preset_name(triada_subghz_preset_t preset);
bool triada_subghz_preset_from_name(const char* name, triada_subghz_preset_t* out);

/* Load the CC1101 register table for the preset (Ook270/Ook650 async OOK,
 * adapted from the Flipper/Momentum presets) and keep the current frequency.
 * Leaves the chip in IDLE. */
bool triada_subghz_set_preset(triada_subghz_t* dev, triada_subghz_preset_t preset);

/* Apply the preset, write the band's default frequency (IDLE afterwards). */
bool triada_subghz_set_band(triada_subghz_t* dev, triada_subghz_band_t band);

/* Set a custom frequency (290..930 MHz accepted). Writes FREQ2/1/0
 * (round(f * 2^16 / 26 MHz)) and leaves the chip in IDLE. */
bool triada_subghz_set_frequency(triada_subghz_t* dev, uint32_t freq_hz);

/* Pure frequency math (host-testable, no bus access). */
uint32_t triada_subghz_freq_to_reg(uint32_t freq_hz);          /* 24-bit FR value */
uint32_t triada_subghz_reg_to_freq(uint32_t reg);              /* reg & 0xFFFFFF -> Hz */
void triada_subghz_reg_to_bytes(uint32_t reg, uint8_t out[3]); /* FREQ2, FREQ1, FREQ0 */

/* ------------------------------------------------------------------ */
/* RSSI / spectrum                                                      */
/* ------------------------------------------------------------------ */

/* Datasheet conversion of the raw RSSI register byte to dBm:
 * dec >= 128 ? (dec - 256) / 2 - 74 : dec / 2 - 74 (LNA offset 74 dB).
 * The datasheet floor is -138 dBm, outside int8_t: values below -128 dBm
 * are clamped to -128. */
int8_t triada_subghz_rssi_raw_to_dbm(uint8_t raw);

/* Read the RSSI status register (0x34) and convert to dBm. */
bool triada_subghz_read_rssi(triada_subghz_t* dev, int8_t* out_dbm);

/* RSSI spectrum scan with the active OOK preset. For each point
 * start_hz + i*step_hz: set frequency, enter RX, wait settle_us, read RSSI.
 * Returns the number of points written (stops early on SPI failure; leaves
 * the chip in IDLE). */
size_t triada_subghz_spectrum_scan(triada_subghz_t* dev, uint32_t start_hz,
                                   uint32_t end_hz, uint32_t step_hz,
                                   int8_t* out_dbm, size_t max_points);

/* ------------------------------------------------------------------ */
/* Raw OOK record (async RX on GDO0) and replay (async TX on GDO0)      */
/* ------------------------------------------------------------------ */

/* Enter RX at freq_hz and start GDO0 edge capture (requires the ESP hooks).
 * Clears the capture ring; rec_first_level is valid after the first edge. */
bool triada_subghz_record_start(triada_subghz_t* dev, uint32_t freq_hz);

/* Drain captured durations (us) into out[]. *overflow (if non-NULL) reports
 * whether the internal ring overflowed since the previous poll, and is
 * cleared. Call periodically (every 10-20 ms). */
size_t triada_subghz_record_poll(triada_subghz_t* dev, uint16_t* out, size_t max,
                                 bool* overflow);

/* Stop capture and return to IDLE. */
void triada_subghz_record_stop(triada_subghz_t* dev);

/* Capture ring primitives (public because the RMT RX ISR calls rec_feed).
 * rec_feed accumulates same-level runs; a level change pushes the finished
 * run into the ring. The first stored duration is saturated at 65535 us
 * (leading idle); later runs longer than 65535 us are split into chunks.
 * On ring overflow the excess is dropped and rec_overflow sticks. */
void triada_subghz_rec_reset(triada_subghz_t* dev);
void triada_subghz_rec_feed(triada_subghz_t* dev, uint8_t level, uint32_t duration_us);
size_t triada_subghz_rec_drain(triada_subghz_t* dev, uint16_t* out, size_t max);

/* Replay raw OOK timings at freq_hz, repeated `repeats` times (>= 1).
 * durations_us[0] is transmitted at LOW level (idle) — that is what
 * recording and .sub parse produce; use triada_subghz_replay_plan()/
 * esp_tx_run() directly for data starting at HIGH level. Requires the ESP
 * hooks. Synchronous (blocks until the last repeat finished). */
bool triada_subghz_replay(triada_subghz_t* dev, const uint16_t* durations_us,
                          size_t count, uint32_t freq_hz, uint8_t repeats);

/* Pure replay planner: build (level, duration) pulses from a duration list.
 * - duration i has level (first_level + i) & 1
 * - durations > 32767 us are split into consecutive same-level pulses
 * - each repeat is padded with a 1 us LOW pulse when the repeat has an odd
 *   pulse count, so every RMT symbol word is fully defined
 * - repeats are emitted back-to-back
 * If out is NULL or max is too small, returns the total pulse count needed
 * without writing anything; otherwise returns the number written. */
size_t triada_subghz_replay_plan(const uint16_t* durations_us, size_t count,
                                 uint8_t first_level, uint8_t repeats,
                                 triada_subghz_pulse_t* out, size_t max);

/* ------------------------------------------------------------------ */
/* Flipper .sub files                                                   */
/* ------------------------------------------------------------------ */

/* Reset a signal struct to defaults (Ook650Async, TE 400, empty). */
void triada_subghz_signal_init(triada_subghz_signal_t* sig);

/* Free raw_data and reset all fields. Safe on zeroed/uninitialized memory. */
void triada_subghz_signal_free(triada_subghz_signal_t* sig);

/* Parse the first signal from Flipper .sub text (NUL-termination optional,
 * len is the text size in bytes). Supported protocols: "Princeton" (Bit,
 * Key, TE) and "RAW" (RAW_Data across any number of lines); other protocols
 * parse their common fields (frequency/preset) but serialize() refuses them.
 * Recognized keys: Filetype, Version, Frequency, Preset, Protocol, Bit,
 * Key (spaced bytes "00 00 ... AB CD" or plain hex), TE/Te, RAW_Data plus
 * bare numeric continuation lines after RAW_Data. Unknown keys are ignored.
 * On success out receives the parsed signal (out's previous allocation, if
 * any, is freed first); on failure out is left zeroed and false is returned. */
bool triada_subghz_sub_parse(const char* text, size_t len, triada_subghz_signal_t* out);

/* Serialize a signal to Flipper .sub text (LF line endings), Flipper- and
 * Momentum-compatible:
 *   Filetype: Flipper SubGhz Key File / Flipper SubGhz RAW File
 *   Version: 1
 *   Frequency / Preset / Protocol [/ Bit / Key / TE | RAW_Data...]
 * RAW_Data is written signed (positive = high, negative = low) in lines of
 * 16 values, each prefixed with "RAW_Data:", preserving raw_first_level.
 * Returns the number of bytes written (excluding the terminating NUL) or
 * 0 on invalid input or when cap is too small; call with out = NULL and
 * cap = 0 to obtain the required size. Only "Princeton" and "RAW" signals
 * are accepted. */
size_t triada_subghz_sub_serialize(const triada_subghz_signal_t* sig, char* out, size_t cap);

/* ------------------------------------------------------------------ */
/* ESP-IDF glue (src/triada_subghz_esp.c; not compiled in host tests)   */
/* ------------------------------------------------------------------ */

/* Allocate and wire the RMT TX/RX backends on the GDO0 pin and install the
 * esp_* hooks into dev. gdo0_gpio_num < 0 selects TRIADA_SUBGHZ_GDO0_GPIO.
 * RMT channels are created lazily per record/replay session (a TX and an RX
 * channel are never enabled at the same time). Returns false on RMT/GPIO
 * allocation failure. */
bool triada_subghz_esp_attach(triada_subghz_t* dev, int gdo0_gpio_num);

/* Release RMT channels and clear the hooks. Safe to call when not attached. */
void triada_subghz_esp_detach(void);

#ifdef __cplusplus
}
#endif
