/* triada_binraw.h - Momentum/Flipper "Bin RAW" validator and decoder for
 * TriadaOS.
 *
 * Pure C11 port of Momentum's lib/subghz/protocols/bin_raw.c:
 *  - triada_binraw_check(): subghz_protocol_bin_raw_check_remote_controller()
 *    (duration classes, TE estimation, gap / recurring / rolling / no-gap
 *    classification and bit recovery).
 *  - triada_binraw_decoder_*: the full streaming decoder state machine
 *    (BinRAWDecoderStepReset/Write/BufFull/NoParse, RSSI-gated capture,
 *    adaptive noise threshold, callback when the burst ends). */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TRIADA_BINRAW_RAW_SIZE 2048u
#define TRIADA_BINRAW_DATA_SIZE 512u
#define TRIADA_BINRAW_MAX_MARKUP 20u
#define TRIADA_BINRAW_THRESHOLD_RSSI (-85.0f)
#define TRIADA_BINRAW_DELTA_RSSI 7.0f
#define TRIADA_BINRAW_MIN_DATA_COUNT 128u

typedef enum {
    TRIADA_BINRAW_TYPE_UNKNOWN = 0,
    TRIADA_BINRAW_TYPE_NO_GAP,
    TRIADA_BINRAW_TYPE_GAP,
    TRIADA_BINRAW_TYPE_GAP_RECURRING,
    TRIADA_BINRAW_TYPE_GAP_ROLLING,
    TRIADA_BINRAW_TYPE_GAP_UNKNOWN,
} triada_binraw_type_t;

typedef struct {
    bool valid;                /* true when check_remote_controller() accepted the capture */
    uint32_t te_us;            /* estimated base pulse width */
    triada_binraw_type_t type; /* classified BinRAWType */
    uint16_t bits;             /* decoded bit count (sum of markup bit counts) */
} triada_binraw_result_t;

typedef struct {
    uint16_t byte_bias;
    uint16_t bit_count;
} triada_binraw_markup_t;

/* Full result of one classification: decoded bit array + markup + hash/key. */
typedef struct {
    bool valid;
    uint32_t te_us;
    triada_binraw_type_t type;
    uint16_t bits;                        /* sum of markup bit counts */
    uint8_t data[TRIADA_BINRAW_DATA_SIZE]; /* decoded bit array (MSB-first bits) */
    triada_binraw_markup_t markup[TRIADA_BINRAW_MAX_MARKUP]; /* zero-terminated */
    uint8_t hash;                         /* blocks_add_bytes() of the first chunk */
    uint16_t key_bits;                    /* markup[0].bit_count */
    uint8_t key[64];                      /* first chunk bytes, zero padded */
} triada_binraw_detail_t;

/* Validate/classify a raw OOK capture.
 * data_raw[]: signed durations in microseconds, positive = HIGH (carrier on),
 * negative = LOW; count is the number of samples (up to 2048 are used for
 * classification, like Momentum's BIN_RAW_BUF_RAW_SIZE). Fills *out when it
 * is not NULL. Returns true when the capture is accepted. NULL / count <= 100
 * -> false. Never reads out of bounds. */
bool triada_binraw_check(const int32_t* data_raw, size_t count, triada_binraw_result_t* out);

/* Same classification, returning the decoded data/markup/key as well. */
bool triada_binraw_check_detail(
    const int32_t* data_raw,
    size_t count,
    triada_binraw_detail_t* out);

/* Human-readable type name for logs/UI. */
const char* triada_binraw_type_name(triada_binraw_type_t type);

/* ---- streaming Bin RAW decoder (Momentum SubGhzProtocolDecoderBinRAW) ---- */

enum {
    TRIADA_BINRAW_STEP_RESET = 0,
    TRIADA_BINRAW_STEP_WRITE,
    TRIADA_BINRAW_STEP_BUF_FULL,
    TRIADA_BINRAW_STEP_NO_PARSE,
};

typedef struct {
    int32_t data_raw[TRIADA_BINRAW_RAW_SIZE];
    size_t data_raw_ind;
    uint8_t step;               /* TRIADA_BINRAW_STEP_* */
    float adaptive_threshold;   /* adaptive_threshold_rssi, starts -85 dBm */
    triada_binraw_detail_t result; /* last accepted frame (valid=true after fire) */
} triada_binraw_decoder_t;

void triada_binraw_decoder_init(triada_binraw_decoder_t* d);
/* subghz_protocol_decoder_bin_raw_reset(): parser_step = NoParse, ind = 0. */
void triada_binraw_decoder_reset(triada_binraw_decoder_t* d);

/* subghz_protocol_decoder_bin_raw_feed(): records edges while step == Write
 * (raw duration signed +HIGH / -LOW); when the 2048-entry raw buffer is full
 * the state switches to BufFull and further edges are dropped until the next
 * RSSI tick. */
void triada_binraw_decoder_feed(triada_binraw_decoder_t* d, uint8_t level, uint32_t duration_us);

/* subghz_protocol_decoder_bin_raw_data_input_rssi(): call once per receiver
 * tick with the current RSSI (dBm). Returns true when a valid capture was
 * just completed (callback fired) and fills d->result. */
bool triada_binraw_decoder_rssi(triada_binraw_decoder_t* d, float rssi_dbm);

#ifdef __cplusplus
}
#endif
