/* triada_binraw.h - Momentum/Flipper "Bin RAW" signal validator for TriadaOS.
 *
 * Pure C11 port of Momentum's subghz_protocol_bin_raw_check_remote_controller()
 * (lib/subghz/protocols/bin_raw.c): decides whether a raw OOK capture looks
 * like a real remote signal (duration classes, TE estimation, gap / repeated
 * frame classification) or just noise. The receiver uses it to decide whether
 * an unrecognized capture should be listed as a RAW (Bin RAW) entry. */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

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

/* Validate/classify a raw OOK capture.
 * data_raw[]: signed durations in microseconds, positive = HIGH (carrier on),
 * negative = LOW; count is the number of samples (up to 2048 are used for
 * classification, like Momentum's BIN_RAW_BUF_RAW_SIZE). Fills *out when it
 * is not NULL. Returns true when the capture is accepted (same boolean as the
 * reference function). NULL / count <= 100 -> false. Never reads out of
 * bounds. */
bool triada_binraw_check(const int32_t* data_raw, size_t count, triada_binraw_result_t* out);

/* Human-readable type name for logs/UI. */
const char* triada_binraw_type_name(triada_binraw_type_t type);

#ifdef __cplusplus
}
#endif
