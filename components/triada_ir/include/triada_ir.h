#pragma once
/*
 * triada_ir - IR backend for TriadaOS (ESP32-S3 + RMT).
 *
 * Provides:
 *   - Flipper-compatible ".ir" file parsing / serialization
 *   - Protocol encoders/decoders: NEC, NECext, Samsung32, SIRC (Sony, 12/15/20
 *     bits), RC5, RC5X, RC6 and RAW (pulse-distance timings)
 *   - ESP-IDF RMT transmitter (GPIO17) / receiver (GPIO18) port
 *   - IR jammer (continuous or modulated 36..40 kHz carrier on GPIO17)
 *
 * Timing conventions:
 *   All timings are microseconds, the list ALWAYS starts with a mark (IR light
 *   on) and strictly alternates mark/space. Encoded frames carry one message
 *   plus a trailing inter-frame gap so that encode -> decode -> encode
 *   round-trips are stable. Protocol timing values follow Flipper's
 *   lib/infrared so that captured .ir files stay compatible.
 *
 * Pure logic lives in src/triada_ir_core.c (host-testable, no ESP-IDF
 * includes); the ESP port lives in src/triada_ir_esp.c.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Board wiring (Triada handheld). */
#define TRIADA_IR_TX_GPIO 17 /* IR LED (transmit / jammer) */
#define TRIADA_IR_RX_GPIO 18 /* IR receiver (demodulator output, idle low) */

/* Safety limits. */
#define TRIADA_IR_MAX_RAW_TIMINGS 1024u /* max timings per RAW signal (Flipper/Momentum parity) */
#define TRIADA_IR_ENCODE_MAX 128u      /* timings enough for any single encoded frame */

/* ------------------------------------------------------------------ */
/* Signals                                                             */
/* ------------------------------------------------------------------ */

typedef enum {
    TRIADA_IR_TYPE_PARSED = 0, /* protocol + address/command */
    TRIADA_IR_TYPE_RAW         /* raw mark/space timing list */
} triada_ir_type_t;

typedef struct {
    char name[32];
    triada_ir_type_t type;
    char protocol[16];  /* "NEC","NECext","Samsung32","SIRC","SIRC15","SIRC20","RC5","RC5X","RC6","RAW" */
    uint32_t address;
    uint32_t command;
    bool has_extended;  /* true for NECext / RC5X */
    uint16_t frequency; /* Hz (raw signals; 38000 default) */
    float duty_cycle;   /* 0..1 (raw signals; 0.33 default) */
    uint16_t* raw;      /* timings list (us, mark first), malloc'd; NULL for parsed */
    size_t raw_count;
} triada_ir_signal_t;

/* Free the heap resources of one signal (its raw timing buffer) and reset
 * the pointer/counter. Safe to call on a zeroed signal; does not free the
 * signal struct itself. */
void triada_ir_signal_free(triada_ir_signal_t* sig);

/* Zero a signal and set sane defaults (frequency 38000, duty 0.33). */
void triada_ir_signal_init(triada_ir_signal_t* sig);

/* Fill a signal as RAW: copies timings into a fresh malloc'd buffer,
 * sets type/protocol to RAW. timings values are stored as-is (they must be
 * <= 65535). Returns false on bad arguments or allocation failure. */
bool triada_ir_signal_set_raw(triada_ir_signal_t* sig, const uint16_t* timings, size_t count,
                              uint16_t frequency_hz, float duty_cycle);

/* ------------------------------------------------------------------ */
/* Protocol helpers (additions over ARCH.md, string API kept intact)   */
/* ------------------------------------------------------------------ */

typedef enum {
    TRIADA_IR_PROTOCOL_UNKNOWN = -1,
    TRIADA_IR_PROTOCOL_NEC = 0,
    TRIADA_IR_PROTOCOL_NEC_EXT,
    TRIADA_IR_PROTOCOL_SAMSUNG32,
    TRIADA_IR_PROTOCOL_SIRC12, /* aka Sony SIRC  */
    TRIADA_IR_PROTOCOL_SIRC15, /* aka Sony SIRC15 */
    TRIADA_IR_PROTOCOL_SIRC20, /* aka Sony SIRC20 */
    TRIADA_IR_PROTOCOL_RC5,
    TRIADA_IR_PROTOCOL_RC5X,
    TRIADA_IR_PROTOCOL_RC6,
    TRIADA_IR_PROTOCOL_RAW
} triada_ir_protocol_t;

/* Flipper-canonical protocol name ("SIRC" for 12-bit Sony, matching .ir files). */
const char* triada_ir_protocol_name(triada_ir_protocol_t p);

/* Resolve a protocol name; case-insensitive. Accepts Flipper names plus the
 * common alias "Sony" (mapped to SIRC12). Returns TRIADA_IR_PROTOCOL_UNKNOWN
 * for NULL or unrecognized names. */
triada_ir_protocol_t triada_ir_protocol_by_name(const char* name);

/* Default carrier frequency per protocol: NEC/NECext/Samsung32 38000 Hz,
 * SIRC* 40000 Hz, RC5/RC5X/RC6 36000 Hz, RAW 38000 Hz. */
uint32_t triada_ir_protocol_frequency_hz(triada_ir_protocol_t p);

/* Default carrier duty cycle (0.33 for every protocol). */
float triada_ir_protocol_duty_cycle(triada_ir_protocol_t p);

/* Minimum number of frame repeats Flipper sends for the protocol
 * (SIRC* -> 3, everything else -> 1). */
uint8_t triada_ir_protocol_repeat_min(triada_ir_protocol_t p);

/* ------------------------------------------------------------------ */
/* Flipper .ir file                                                    */
/* ------------------------------------------------------------------ */

/* Parse all signals from an .ir file image. `out` receives up to `max`
 * entries (caller-provided array); each entry's raw timing buffer is
 * malloc'd and must be released with triada_ir_signal_free(). Entries whose
 * protocol is not supported (e.g. Kaseikyo) or whose fields are malformed
 * are skipped gracefully. Returns the number of entries stored. */
size_t triada_ir_file_parse(const char* text, size_t len, triada_ir_signal_t* out, size_t max);

/* Same as triada_ir_file_parse but additionally reports how many entries
 * were skipped (unknown protocol / malformed). `skipped` may be NULL. */
size_t triada_ir_file_parse_ex(const char* text, size_t len, triada_ir_signal_t* out, size_t max,
                               size_t* skipped);

/* Convenience wrapper: parses the whole file into a malloc'd array of
 * signals (grown as needed). *count receives the number of entries. The
 * caller must triada_ir_signal_free() each entry and free() the array.
 * Returns NULL (and *count = 0) on error or when the file holds no valid
 * signals. */
triada_ir_signal_t* triada_ir_file_parse_alloc(const char* text, size_t len, size_t* count);

/* Serialize `count` signals as a Flipper-compatible .ir text (header +
 * one block per signal, entries with unknown protocol / empty raw data are
 * skipped). Writes at most `cap` bytes; returns the number of bytes written
 * (excluding the terminating NUL which is always appended when it fits), or
 * 0 if the buffer is too small (output content is undefined then). */
size_t triada_ir_file_serialize(const triada_ir_signal_t* sigs, size_t count, char* out,
                                size_t cap);

/* ------------------------------------------------------------------ */
/* IR libraries (universal remotes)                                    */
/* ------------------------------------------------------------------ */

/* A Flipper "IR library file" holds many remotes of one category stacked
 * together, each entry tagged with the button it emulates ("name: Power").
 * The parser above accepts both "IR signals file" and "IR library file". */

/* Collect the byte offsets (relative to `text`) of every entry whose name
 * equals `name` (exact, case-sensitive match). Up to `max` offsets are stored
 * in `offsets` (may be NULL / 0 to only count); returns the total number of
 * matching entries. */
size_t triada_ir_lib_find(const char* text, size_t len, const char* name, size_t* offsets,
                          size_t max);

/* Parse one library entry whose "name:" line starts at `offset` (as returned
 * by triada_ir_lib_find), stopping at the next entry or end of image. On
 * success fills `out` (caller frees with triada_ir_signal_free) and returns
 * true. Unsupported protocols / malformed entries return false. */
bool triada_ir_lib_read(const char* text, size_t len, size_t offset, triada_ir_signal_t* out);

/* Universal remote categories ported from Momentum's IR app: each category
 * names an embedded library asset plus the button records it exposes. */
typedef struct {
    const char* file; /* asset name, e.g. "tv.ir" */
    const char* title; /* menu label, e.g. "TVs" */
    size_t button_count;
    const char* const* buttons; /* record names inside the library */
} triada_ir_universal_category_t;

size_t triada_ir_universal_count(void);
const triada_ir_universal_category_t* triada_ir_universal_get(size_t index);

/* Read-only access to a universal library asset baked into the firmware
 * (implemented in src/triada_ir_assets.c). Returns false when unknown. */
bool triada_ir_universal_asset(const char* file, const char** data, size_t* len);

/* ------------------------------------------------------------------ */
/* Protocol <-> timings                                                */
/* ------------------------------------------------------------------ */

/* Encode one signal into a mark/space timing list (us, starts with mark).
 * RAW signals are copied as-is; parsed signals are encoded per protocol
 * (NEC/NECext/Samsung32/SIRC12/15/20/RC5/RC5X/RC6). Address/command are
 * range-checked per protocol. The RC5/RC6 toggle bit is 0 for a single
 * frame (repeats are identical frames, matching real remotes). Writes at
 * most `max` timings (TRIADA_IR_ENCODE_MAX is always enough for one frame),
 * returns false on bad arguments, unsupported protocol, out-of-range
 * address/command or buffer overflow. */
bool triada_ir_encode(const triada_ir_signal_t* sig, uint16_t* out_us, size_t max, size_t* count);

/* Decode a mark/space timing list into a signal. Tries NEC, NECext, Samsung32,
 * SIRC 12/15/20, RC5/RC5X and RC6 with +/-25% pulse tolerance; on success
 * fills `out` as a PARSED signal (protocol/address/command, out->raw stays
 * NULL). If no protocol matches, `out` becomes a RAW signal owning a copy of
 * the timings (free with triada_ir_signal_free()). Returns false only on bad
 * arguments (NULL timings, count 0, NULL out). */
bool triada_ir_decode(const uint16_t* timings_us, size_t count, triada_ir_signal_t* out);

/* ------------------------------------------------------------------ */
/* ESP port (RMT) - implemented in src/triada_ir_esp.c                 */
/* ------------------------------------------------------------------ */

/* Transmit one timing list on GPIO17, blocking until the frame has left the
 * wire. carrier_hz is modulated onto marks via the RMT carrier hardware
 * (use 36000..40000; 0 disables the carrier). duty is 0..1 (0.33 typical;
 * values outside 0.01..0.99 fall back to 0.33). Durations longer than 32767
 * us are split across consecutive same-level symbols. Not usable while the
 * jammer is running (both share GPIO17). */
bool triada_ir_tx_send(const uint16_t* timings_us, size_t count, uint32_t carrier_hz, float duty);

/* Convenience: encode a signal and send it `repeats` times (1 = single
 * frame). Carrier/duty are taken from the protocol (or from the signal for
 * RAW). Useful for SIRC which wants 3 repeats
 * (see triada_ir_protocol_repeat_min). */
bool triada_ir_tx_send_signal(const triada_ir_signal_t* sig, uint8_t repeats);

/* Start capturing IR on GPIO18 (RMT RX, 1 us resolution). Frames are
 * terminated by an idle gap (25 ms timeout) and buffered; the latest frame
 * wins, older unconsumed frames raise the overflow flag. */
bool triada_ir_rx_start(void);

/* Fetch the most recently captured frame as a mark/space timing list (us,
 * starts with mark). Durations shorter than 50 us are treated as glitches
 * and merged into the preceding duration. Returns 0 when no new frame is
 * available. *overflow (if non-NULL) reports whether data was lost (frame
 * overrun or output truncation). Calling this re-arms the receiver. */
size_t triada_ir_rx_poll(uint16_t* out_us, size_t max, bool* overflow);

/* Stop the receiver and release its RMT channel. */
void triada_ir_rx_stop(void);

/* Start the IR jammer on GPIO17: continuous carrier when modulated == false,
 * pseudo-random on/off gated bursts when modulated == true. carrier_hz is
 * clamped to 10000..100000 (38000 when 0). Runs forever until
 * triada_ir_jammer_stop(); tears down the TX channel if it was active
 * (triada_ir_tx_send() recreates it on demand afterwards). */
bool triada_ir_jammer_start(uint32_t carrier_hz, bool modulated);

/* Stop the jammer and release its RMT channel / GPIO. */
void triada_ir_jammer_stop(void);

/* Park GPIO17 LOW as a plain output so the active-high IR LED driver stays
 * off. Call once at boot (the transmit / jammer paths park the pin
 * themselves after every use). */
void triada_ir_hw_init(void);

#ifdef __cplusplus
}
#endif
