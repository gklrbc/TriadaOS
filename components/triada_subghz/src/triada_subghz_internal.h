#pragma once

/* Internal helpers shared between triada_subghz_core.c and
 * triada_subghz_protocols.c (static OOK protocol pack). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "triada_subghz.h"

typedef enum {
    SG_PROTO_UNKNOWN = -1,
    SG_PROTO_PRINCETON = 0,
    SG_PROTO_CAME,
    SG_PROTO_NICE_FLO,
    SG_PROTO_GATETX,
    SG_PROTO_LINEAR,
    SG_PROTO_COUNT
} sg_proto_id_t;

/* Protocol name lookup (exact Flipper names: "Princeton", "CAME",
 * "Nice FLO", "GateTX", "Linear"; case-insensitive). */
sg_proto_id_t sg_proto_by_name(const char* name);
const char* sg_proto_name(sg_proto_id_t id);

/* Default TE (us) used when a .sub key file has no TE field. */
uint16_t sg_proto_default_te(sg_proto_id_t id);

/* True when the bit count is valid for the protocol. */
bool sg_proto_bits_ok(sg_proto_id_t id, uint8_t bits);

/* Static-protocol recognisers (CAME / Nice FLO / GateTX / Linear) tried by
 * triada_subghz_analyze() when the Princeton/PWM family did not match. */
bool sg_proto_analyze(const uint16_t* durations_us, size_t count, uint8_t first_level,
                      triada_subghz_analysis_t* out);

/* Robust base-pulse (TE) candidates: clusters HIGH pulse widths (a few narrow
 * glitch spikes no longer poison the estimate) and derives c, c/2, c/3 from
 * the most populated clusters. Returns the number of candidates written. */
size_t sg_anz_te_candidates(const uint16_t* d, size_t count, uint8_t fl, uint32_t* out,
                            size_t max);
