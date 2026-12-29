/* triada_proto_extra.c - coordinator for the extended protocol packs.
 *
 * Each group lives in its own translation unit (triada_proto_gN.c) and
 * exposes one triada_proto_gN_analyze() entry point; the groups cover
 * Momentum/Flipper OOK protocols outside the built-in static pack. */

#include "triada_proto_extra.h"

#include <string.h>

bool triada_proto_extra_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                                triada_proto_extra_t* out) {
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (d == NULL || count == 0u) {
        return false;
    }
    const triada_proto_extra_fn groups[] = {
        triada_proto_g1_analyze, triada_proto_g2_analyze, triada_proto_g3_analyze,
        triada_proto_g4_analyze, triada_proto_g5_analyze, triada_proto_g6_analyze,
    };
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); i++) {
        triada_proto_extra_t r;
        memset(&r, 0, sizeof(r));
        if (groups[i](d, count, first_level, &r) && r.valid) {
            *out = r;
            return true;
        }
    }
    return false;
}
