#pragma once
/* triada_proto_extra - additional static OOK protocol recognisers ported from
 * Momentum's lib/subghz/protocols decoders (Holtek/MegaCode/CAME/Nice/FAAC/
 * Alutech/Marantec/Hormann/Somfy/Linear/Intertechno/... family).
 *
 * Pure C11, no ESP-IDF / Furi dependencies. Each protocol group lives in its
 * own source file (src/triada_proto_gN.c) and exposes one entry point;
 * triada_proto_extra.c tries them in order and the core analyzer copies the
 * first match into triada_subghz_analysis_t. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool valid;
    char protocol[24];   /* exact Momentum/Flipper protocol name */
    uint64_t key;        /* decoded data bits, MSB-first, low bit_count bits */
    uint8_t bit_count;   /* number of decoded bits (1..64) */
    uint16_t te_us;      /* nominal base pulse width, microseconds */
    uint8_t repeats;     /* number of identical complete frames seen (>= 1) */
    uint8_t sync_ratio;  /* header/sync ratio in TE units (0 when unused) */
} triada_proto_extra_t;

/* Capture convention: duration i has level first_level XOR (i & 1), where
 * 1 = carrier on (HIGH) and 0 = carrier off (LOW). A leading idle LOW gap is
 * normally present. Implementations must scan the whole capture, tolerate
 * width jitter per the Momentum decoder constants, count identical repeated
 * frames, never read out of bounds, and reject NULL/empty input cleanly.
 * Fill *out (valid=true + all fields) and return true on a match. */
typedef bool (*triada_proto_extra_fn)(const uint16_t* d, size_t count, uint8_t first_level,
                                      triada_proto_extra_t* out);

/* Group entry points (one translation unit per group). */
bool triada_proto_g1_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                             triada_proto_extra_t* out);
bool triada_proto_g2_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                             triada_proto_extra_t* out);
bool triada_proto_g3_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                             triada_proto_extra_t* out);
bool triada_proto_g4_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                             triada_proto_extra_t* out);
bool triada_proto_g5_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                             triada_proto_extra_t* out);
bool triada_proto_g6_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                             triada_proto_extra_t* out);


/* Combined entry: tries every group in order and returns the first match. */
bool triada_proto_extra_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                                triada_proto_extra_t* out);

#ifdef __cplusplus
}
#endif
