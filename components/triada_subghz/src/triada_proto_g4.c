/* Extra OOK protocol recognisers, group 4: LinearDelta3, Intertechno_V3,
 * Doitrand and Elplast.
 *
 * Faithful C11 ports of the Momentum decoders in
 * lib/subghz/protocols/{linear_delta3,intertechno_v3,doitrand,elplast}.c:
 * the edge-by-edge feed() state machines, DURATION_DIFF timing windows,
 * header/sync detection, minimum bit counts and frame-completion rules are
 * kept exactly as in the reference, including the LinearDelta3 rule that a
 * word is only reported after the same 8-bit word has been decoded twice in
 * a row (last_data check).
 *
 *   LinearDelta3   TE 500 us, long 2000 us, delta 150, 8 bits. LOW header
 *                  70*TE (+-24*delta), then bits starting at HIGH:
 *                  1 = HIGH TE + LOW 7*TE, 0 = HIGH 4*TE + LOW 4*TE. A LOW
 *                  gap >= 10*TE ends the frame and adds the trailing bit
 *                  from the last HIGH; the guard gap is 73*TE (bit 0 = 1)
 *                  or 70*TE (bit 0 = 0) and re-arms the header window.
 *   Intertechno_V3 TE 275 us, long 1375 us, delta 150, 32 bits (36 with
 *                  dimming). LOW header 37*TE (+-15*delta), HIGH TE, LOW
 *                  10*TE (+-3*delta) sync; every bit is two HIGH TE strokes
 *                  separated by LOW TE (bit 0) or LOW 5*TE (bit 1); a LOW
 *                  gap >= 11*TE ends the frame (also at the next frame's
 *                  header, which chains repeats). At decode_count_bit == 27
 *                  a LOW TE after HIGH TE adds a 0 (dimming stroke).
 *   Doitrand       TE 400 us, long 1100 us, delta 150, 37 bits. LOW header
 *                  62*TE (+-30*delta), HIGH start bit ~2*TE (+-3*delta),
 *                  bits LOW-first: 0 = LOW TE + HIGH long, 1 = LOW long +
 *                  HIGH TE (long +-3*delta); a LOW gap >= 10*TE + delta
 *                  ends the frame, clears the shift register and re-arms
 *                  the start-bit detector.
 *   Elplast        TE 230 us, long 1550 us, delta 160, 18 bits. No header:
 *                  frames are delimited by a LOW gap of 8*long
 *                  (+-13*delta); 1 = HIGH long + LOW TE, 0 = HIGH TE +
 *                  LOW long, and the last bit's LOW is itself the gap, so
 *                  the trailing bit is taken from that gap's HIGH.
 *
 * A decoded frame is what the reference decoder callback would receive:
 * decode_data (MSB-first) and decode_count_bit. The whole capture is
 * scanned and identical repeated frames are counted (up to 255).
 *
 * Duration lists follow the component convention: element i has level
 * first_level XOR (i & 1), 1 = carrier on (HIGH), 0 = carrier off (LOW). */

#include "triada_proto_extra.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Decoder block port (lib/subghz/blocks/decoder.h)                     */
/* ------------------------------------------------------------------ */

#define G4_DURATION_DIFF(x, y) \
    (((uint32_t)(x) < (uint32_t)(y)) ? ((uint32_t)(y) - (uint32_t)(x)) \
                                     : ((uint32_t)(x) - (uint32_t)(y)))

typedef struct {
    uint32_t parser_step;
    uint32_t te_last;
    uint64_t decode_data;
    uint8_t decode_count_bit;
} g4_block_dec_t;

static void g4_block_add_bit(g4_block_dec_t* dec, uint8_t bit) {
    dec->decode_data = (dec->decode_data << 1) | (uint64_t)(bit & 1u);
    dec->decode_count_bit++;
}

/* Level of capture element i per the component convention. */
static bool g4_elem_level(uint8_t first_level, size_t i) {
    return ((((uint8_t)first_level ^ (uint8_t)(i & 1u)) & 1u) != 0u);
}

/* Decoded frames: first frame + count of identical repeats (<= 255). */
typedef struct {
    bool have;
    uint64_t key;
    uint8_t bit_count;
    uint8_t repeats;
} g4_frames_t;

/* The decoder callback equivalent: generic.data / data_count_bit. */
static void g4_frames_add(g4_frames_t* fr, uint64_t data, uint8_t bits) {
    if(!fr->have) {
        fr->have = true;
        fr->key = data;
        fr->bit_count = bits;
        fr->repeats = 1u;
    } else if(fr->key == data && fr->bit_count == bits) {
        if(fr->repeats < 255u) {
            fr->repeats++;
        }
    }
}

static uint64_t g4_key_mask(uint8_t bits) {
    return (bits >= 64u) ? UINT64_MAX : ((UINT64_C(1) << bits) - UINT64_C(1));
}

static void g4_report(triada_proto_extra_t* out, const char* name, const g4_frames_t* fr,
                      uint16_t te_us, uint8_t sync_ratio) {
    size_t i = 0u;
    out->valid = true;
    while(i + 1u < sizeof(out->protocol) && name[i] != '\0') {
        out->protocol[i] = name[i];
        i++;
    }
    out->protocol[i] = '\0';
    out->key = fr->key & g4_key_mask(fr->bit_count);
    out->bit_count = fr->bit_count;
    out->te_us = te_us;
    out->repeats = fr->repeats;
    out->sync_ratio = sync_ratio;
}

/* ------------------------------------------------------------------ */
/* LinearDelta3 (linear_delta3.c)                                       */
/* ------------------------------------------------------------------ */

#define G4_LIN_TE_SHORT 500u
#define G4_LIN_TE_LONG 2000u
#define G4_LIN_TE_DELTA 150u
#define G4_LIN_MIN_BITS 8u
#define G4_LIN_NAME "LinearDelta3"
#define G4_LIN_SYNC_RATIO 70u

typedef enum {
    G4_LIN_STEP_RESET = 0,
    G4_LIN_STEP_SAVE_DURATION,
    G4_LIN_STEP_CHECK_DURATION,
} G4_LIN_STEP;

typedef struct {
    g4_block_dec_t dec;
    uint32_t last_data;
} g4_lin_state_t;

static void g4_linear_feed(g4_lin_state_t* st, g4_frames_t* fr, bool level, uint32_t duration) {
    g4_block_dec_t* dec = &st->dec;

    switch(dec->parser_step) {
    case G4_LIN_STEP_RESET:
        if((!level) &&
           (G4_DURATION_DIFF(duration, G4_LIN_TE_SHORT * 70u) < G4_LIN_TE_DELTA * 24u)) {
            /* Found header Linear */
            dec->decode_data = 0u;
            dec->decode_count_bit = 0u;
            dec->parser_step = (uint32_t)G4_LIN_STEP_SAVE_DURATION;
        }
        break;
    case G4_LIN_STEP_SAVE_DURATION:
        if(level) {
            dec->te_last = duration;
            dec->parser_step = (uint32_t)G4_LIN_STEP_CHECK_DURATION;
        } else {
            dec->parser_step = (uint32_t)G4_LIN_STEP_RESET;
        }
        break;
    case G4_LIN_STEP_CHECK_DURATION:
        if(!level) {
            if(duration >= (G4_LIN_TE_SHORT * 10u)) {
                dec->parser_step = (uint32_t)G4_LIN_STEP_RESET;
                if(G4_DURATION_DIFF(dec->te_last, G4_LIN_TE_SHORT) < G4_LIN_TE_DELTA) {
                    g4_block_add_bit(dec, 1u);
                } else if(G4_DURATION_DIFF(dec->te_last, G4_LIN_TE_LONG) < G4_LIN_TE_DELTA) {
                    g4_block_add_bit(dec, 0u);
                }
                if(dec->decode_count_bit == G4_LIN_MIN_BITS) {
                    if((st->last_data == dec->decode_data) && st->last_data) {
                        g4_frames_add(fr, dec->decode_data, dec->decode_count_bit);
                    }
                    dec->parser_step = (uint32_t)G4_LIN_STEP_SAVE_DURATION;
                    st->last_data = (uint32_t)dec->decode_data;
                }
                break;
            }

            if((G4_DURATION_DIFF(dec->te_last, G4_LIN_TE_SHORT) < G4_LIN_TE_DELTA) &&
               (G4_DURATION_DIFF(duration, G4_LIN_TE_SHORT * 7u) < G4_LIN_TE_DELTA)) {
                g4_block_add_bit(dec, 1u);
                dec->parser_step = (uint32_t)G4_LIN_STEP_SAVE_DURATION;
            } else if((G4_DURATION_DIFF(dec->te_last, G4_LIN_TE_LONG) < G4_LIN_TE_DELTA) &&
                      (G4_DURATION_DIFF(duration, G4_LIN_TE_LONG) < G4_LIN_TE_DELTA)) {
                g4_block_add_bit(dec, 0u);
                dec->parser_step = (uint32_t)G4_LIN_STEP_SAVE_DURATION;
            } else {
                dec->parser_step = (uint32_t)G4_LIN_STEP_RESET;
            }
        } else {
            dec->parser_step = (uint32_t)G4_LIN_STEP_RESET;
        }
        break;
    default:
        break;
    }
}

static bool g4_linear_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                              triada_proto_extra_t* out) {
    g4_lin_state_t st;
    g4_frames_t fr;
    size_t i;

    st.dec.parser_step = (uint32_t)G4_LIN_STEP_RESET;
    st.dec.te_last = 0u;
    st.dec.decode_data = 0u;
    st.dec.decode_count_bit = 0u;
    st.last_data = 0u;
    fr.have = false;
    fr.key = 0u;
    fr.bit_count = 0u;
    fr.repeats = 0u;

    for(i = 0u; i < count; i++) {
        g4_linear_feed(&st, &fr, g4_elem_level(first_level, i), (uint32_t)d[i]);
    }
    if(!fr.have) {
        return false;
    }
    g4_report(out, G4_LIN_NAME, &fr, G4_LIN_TE_SHORT, G4_LIN_SYNC_RATIO);
    return true;
}

/* ------------------------------------------------------------------ */
/* Intertechno_V3 (intertechno_v3.c)                                    */
/* ------------------------------------------------------------------ */

#define G4_ITV_TE_SHORT 275u
#define G4_ITV_TE_LONG 1375u
#define G4_ITV_TE_DELTA 150u
#define G4_ITV_MIN_BITS 32u
#define G4_ITV_DIMM_BITS 36u
#define G4_ITV_NAME "Intertechno_V3"
#define G4_ITV_SYNC_RATIO 37u

typedef enum {
    G4_ITV_STEP_RESET = 0,
    G4_ITV_STEP_START_SYNC,
    G4_ITV_STEP_FOUND_SYNC,
    G4_ITV_STEP_START_DURATION,
    G4_ITV_STEP_SAVE_DURATION,
    G4_ITV_STEP_CHECK_DURATION,
    G4_ITV_STEP_END_DURATION,
} G4_ITV_STEP;

typedef struct {
    g4_block_dec_t dec;
} g4_itv_state_t;

static void g4_intertechno_feed(g4_itv_state_t* st, g4_frames_t* fr, bool level,
                                uint32_t duration) {
    g4_block_dec_t* dec = &st->dec;

    switch(dec->parser_step) {
    case G4_ITV_STEP_RESET:
        if((!level) &&
           (G4_DURATION_DIFF(duration, G4_ITV_TE_SHORT * 37u) < G4_ITV_TE_DELTA * 15u)) {
            dec->parser_step = (uint32_t)G4_ITV_STEP_START_SYNC;
        }
        break;
    case G4_ITV_STEP_START_SYNC:
        if(level && (G4_DURATION_DIFF(duration, G4_ITV_TE_SHORT) < G4_ITV_TE_DELTA)) {
            dec->parser_step = (uint32_t)G4_ITV_STEP_FOUND_SYNC;
        } else {
            dec->parser_step = (uint32_t)G4_ITV_STEP_RESET;
        }
        break;
    case G4_ITV_STEP_FOUND_SYNC:
        if(!level && (G4_DURATION_DIFF(duration, G4_ITV_TE_SHORT * 10u) <
                      G4_ITV_TE_DELTA * 3u)) {
            dec->parser_step = (uint32_t)G4_ITV_STEP_START_DURATION;
            dec->decode_data = 0u;
            dec->decode_count_bit = 0u;
        } else {
            dec->parser_step = (uint32_t)G4_ITV_STEP_RESET;
        }
        break;
    case G4_ITV_STEP_START_DURATION:
        if(level && (G4_DURATION_DIFF(duration, G4_ITV_TE_SHORT) < G4_ITV_TE_DELTA)) {
            dec->parser_step = (uint32_t)G4_ITV_STEP_SAVE_DURATION;
        } else {
            dec->parser_step = (uint32_t)G4_ITV_STEP_RESET;
        }
        break;
    case G4_ITV_STEP_SAVE_DURATION:
        if(!level) { /* save interval */
            if(duration >= (G4_ITV_TE_SHORT * 11u)) {
                dec->parser_step = (uint32_t)G4_ITV_STEP_START_SYNC;
                if((dec->decode_count_bit == G4_ITV_MIN_BITS) ||
                   (dec->decode_count_bit == G4_ITV_DIMM_BITS)) {
                    g4_frames_add(fr, dec->decode_data, dec->decode_count_bit);
                }
                break;
            }
            dec->te_last = duration;
            dec->parser_step = (uint32_t)G4_ITV_STEP_CHECK_DURATION;
        } else {
            dec->parser_step = (uint32_t)G4_ITV_STEP_RESET;
        }
        break;
    case G4_ITV_STEP_CHECK_DURATION:
        if(level) {
            /* Add 0 bit */
            if((G4_DURATION_DIFF(dec->te_last, G4_ITV_TE_SHORT) < G4_ITV_TE_DELTA) &&
               (G4_DURATION_DIFF(duration, G4_ITV_TE_SHORT) < G4_ITV_TE_DELTA)) {
                g4_block_add_bit(dec, 0u);
                dec->parser_step = (uint32_t)G4_ITV_STEP_END_DURATION;
            } else if(
                /* Add 1 bit */
                (G4_DURATION_DIFF(dec->te_last, G4_ITV_TE_LONG) < G4_ITV_TE_DELTA * 2u) &&
                (G4_DURATION_DIFF(duration, G4_ITV_TE_SHORT) < G4_ITV_TE_DELTA)) {
                g4_block_add_bit(dec, 1u);
                dec->parser_step = (uint32_t)G4_ITV_STEP_END_DURATION;
            } else if(
                /* Add dimm_state */
                (G4_DURATION_DIFF(dec->te_last, G4_ITV_TE_SHORT) < G4_ITV_TE_DELTA * 2u) &&
                (G4_DURATION_DIFF(duration, G4_ITV_TE_SHORT) < G4_ITV_TE_DELTA) &&
                (dec->decode_count_bit == 27u)) {
                g4_block_add_bit(dec, 0u);
                dec->parser_step = (uint32_t)G4_ITV_STEP_END_DURATION;
            } else {
                dec->parser_step = (uint32_t)G4_ITV_STEP_RESET;
            }
        } else {
            dec->parser_step = (uint32_t)G4_ITV_STEP_RESET;
        }
        break;
    case G4_ITV_STEP_END_DURATION:
        if(!level && ((G4_DURATION_DIFF(duration, G4_ITV_TE_SHORT) < G4_ITV_TE_DELTA) ||
                      (G4_DURATION_DIFF(duration, G4_ITV_TE_LONG) < G4_ITV_TE_DELTA * 2u))) {
            dec->parser_step = (uint32_t)G4_ITV_STEP_START_DURATION;
        } else {
            dec->parser_step = (uint32_t)G4_ITV_STEP_RESET;
        }
        break;
    default:
        break;
    }
}

static bool g4_intertechno_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                                   triada_proto_extra_t* out) {
    g4_itv_state_t st;
    g4_frames_t fr;
    size_t i;

    st.dec.parser_step = (uint32_t)G4_ITV_STEP_RESET;
    st.dec.te_last = 0u;
    st.dec.decode_data = 0u;
    st.dec.decode_count_bit = 0u;
    fr.have = false;
    fr.key = 0u;
    fr.bit_count = 0u;
    fr.repeats = 0u;

    for(i = 0u; i < count; i++) {
        g4_intertechno_feed(&st, &fr, g4_elem_level(first_level, i), (uint32_t)d[i]);
    }
    if(!fr.have) {
        return false;
    }
    g4_report(out, G4_ITV_NAME, &fr, G4_ITV_TE_SHORT, G4_ITV_SYNC_RATIO);
    return true;
}

/* ------------------------------------------------------------------ */
/* Doitrand (doitrand.c)                                                */
/* ------------------------------------------------------------------ */

#define G4_DOI_TE_SHORT 400u
#define G4_DOI_TE_LONG 1100u
#define G4_DOI_TE_DELTA 150u
#define G4_DOI_MIN_BITS 37u
#define G4_DOI_NAME "Doitrand"
#define G4_DOI_SYNC_RATIO 62u

typedef enum {
    G4_DOI_STEP_RESET = 0,
    G4_DOI_STEP_FOUND_START_BIT,
    G4_DOI_STEP_SAVE_DURATION,
    G4_DOI_STEP_CHECK_DURATION,
} G4_DOI_STEP;

typedef struct {
    g4_block_dec_t dec;
} g4_doi_state_t;

static void g4_doitrand_feed(g4_doi_state_t* st, g4_frames_t* fr, bool level,
                             uint32_t duration) {
    g4_block_dec_t* dec = &st->dec;

    switch(dec->parser_step) {
    case G4_DOI_STEP_RESET:
        if((!level) &&
           (G4_DURATION_DIFF(duration, G4_DOI_TE_SHORT * 62u) < G4_DOI_TE_DELTA * 30u)) {
            /* Found preamble */
            dec->parser_step = (uint32_t)G4_DOI_STEP_FOUND_START_BIT;
        }
        break;
    case G4_DOI_STEP_FOUND_START_BIT:
        if(level && (G4_DURATION_DIFF(duration, (G4_DOI_TE_SHORT * 2u)) <
                     G4_DOI_TE_DELTA * 3u)) {
            /* Found start bit */
            dec->parser_step = (uint32_t)G4_DOI_STEP_SAVE_DURATION;
            dec->decode_data = 0u;
            dec->decode_count_bit = 0u;
        } else {
            dec->parser_step = (uint32_t)G4_DOI_STEP_RESET;
        }
        break;
    case G4_DOI_STEP_SAVE_DURATION:
        if(!level) {
            if(duration >= ((G4_DOI_TE_SHORT * 10u) + G4_DOI_TE_DELTA)) {
                dec->parser_step = (uint32_t)G4_DOI_STEP_FOUND_START_BIT;
                if(dec->decode_count_bit == G4_DOI_MIN_BITS) {
                    g4_frames_add(fr, dec->decode_data, dec->decode_count_bit);
                }
                dec->decode_data = 0u;
                dec->decode_count_bit = 0u;
                break;
            } else {
                dec->te_last = duration;
                dec->parser_step = (uint32_t)G4_DOI_STEP_CHECK_DURATION;
            }
        }
        break;
    case G4_DOI_STEP_CHECK_DURATION:
        if(level) {
            if((G4_DURATION_DIFF(dec->te_last, G4_DOI_TE_SHORT) < G4_DOI_TE_DELTA) &&
               (G4_DURATION_DIFF(duration, G4_DOI_TE_LONG) < G4_DOI_TE_DELTA * 3u)) {
                g4_block_add_bit(dec, 0u);
                dec->parser_step = (uint32_t)G4_DOI_STEP_SAVE_DURATION;
            } else if((G4_DURATION_DIFF(dec->te_last, G4_DOI_TE_LONG) <
                       G4_DOI_TE_DELTA * 3u) &&
                      (G4_DURATION_DIFF(duration, G4_DOI_TE_SHORT) < G4_DOI_TE_DELTA)) {
                g4_block_add_bit(dec, 1u);
                dec->parser_step = (uint32_t)G4_DOI_STEP_SAVE_DURATION;
            } else {
                dec->parser_step = (uint32_t)G4_DOI_STEP_RESET;
            }
        } else {
            dec->parser_step = (uint32_t)G4_DOI_STEP_RESET;
        }
        break;
    default:
        break;
    }
}

static bool g4_doitrand_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                                triada_proto_extra_t* out) {
    g4_doi_state_t st;
    g4_frames_t fr;
    size_t i;

    st.dec.parser_step = (uint32_t)G4_DOI_STEP_RESET;
    st.dec.te_last = 0u;
    st.dec.decode_data = 0u;
    st.dec.decode_count_bit = 0u;
    fr.have = false;
    fr.key = 0u;
    fr.bit_count = 0u;
    fr.repeats = 0u;

    for(i = 0u; i < count; i++) {
        g4_doitrand_feed(&st, &fr, g4_elem_level(first_level, i), (uint32_t)d[i]);
    }
    if(!fr.have) {
        return false;
    }
    g4_report(out, G4_DOI_NAME, &fr, G4_DOI_TE_SHORT, G4_DOI_SYNC_RATIO);
    return true;
}

/* ------------------------------------------------------------------ */
/* Elplast (elplast.c)                                                  */
/* ------------------------------------------------------------------ */

#define G4_ELP_TE_SHORT 230u
#define G4_ELP_TE_LONG 1550u
#define G4_ELP_TE_DELTA 160u
#define G4_ELP_MIN_BITS 18u
#define G4_ELP_NAME "Elplast"
#define G4_ELP_SYNC_RATIO 0u /* no header, gap-delimited */

typedef enum {
    G4_ELP_STEP_RESET = 0,
    G4_ELP_STEP_SAVE_DURATION,
    G4_ELP_STEP_CHECK_DURATION,
} G4_ELP_STEP;

typedef struct {
    g4_block_dec_t dec;
} g4_elp_state_t;

static void g4_elplast_feed(g4_elp_state_t* st, g4_frames_t* fr, bool level,
                            uint32_t duration) {
    g4_block_dec_t* dec = &st->dec;

    switch(dec->parser_step) {
    case G4_ELP_STEP_RESET:
        if((!level) &&
           (G4_DURATION_DIFF(duration, G4_ELP_TE_LONG * 8u) < G4_ELP_TE_DELTA * 13u)) {
            /* Found gap */
            dec->decode_data = 0u;
            dec->decode_count_bit = 0u;
            dec->parser_step = (uint32_t)G4_ELP_STEP_SAVE_DURATION;
        }
        break;
    case G4_ELP_STEP_SAVE_DURATION:
        if(level) {
            dec->te_last = duration;
            dec->parser_step = (uint32_t)G4_ELP_STEP_CHECK_DURATION;
        } else {
            dec->parser_step = (uint32_t)G4_ELP_STEP_RESET;
        }
        break;
    case G4_ELP_STEP_CHECK_DURATION:
        if(!level) {
            /* Bit 1: long HIGH (te_last) + short LOW */
            if((G4_DURATION_DIFF(dec->te_last, G4_ELP_TE_LONG) < G4_ELP_TE_DELTA) &&
               (G4_DURATION_DIFF(duration, G4_ELP_TE_SHORT) < G4_ELP_TE_DELTA)) {
                g4_block_add_bit(dec, 1u);
                dec->parser_step = (uint32_t)G4_ELP_STEP_SAVE_DURATION;
                /* Bit 0: short HIGH (te_last) + long LOW */
            } else if((G4_DURATION_DIFF(dec->te_last, G4_ELP_TE_SHORT) < G4_ELP_TE_DELTA) &&
                      (G4_DURATION_DIFF(duration, G4_ELP_TE_LONG) < G4_ELP_TE_DELTA)) {
                g4_block_add_bit(dec, 0u);
                dec->parser_step = (uint32_t)G4_ELP_STEP_SAVE_DURATION;
            } else if(
                /* End of the key: next gap */
                G4_DURATION_DIFF(duration, G4_ELP_TE_LONG * 8u) < G4_ELP_TE_DELTA * 13u) {
                /* Add the trailing bit carried by the gap's HIGH
                 * (only bit 0 was found on the remotes). */
                if(G4_DURATION_DIFF(dec->te_last, G4_ELP_TE_LONG) < G4_ELP_TE_DELTA) {
                    g4_block_add_bit(dec, 1u);
                }
                if(G4_DURATION_DIFF(dec->te_last, G4_ELP_TE_SHORT) < G4_ELP_TE_DELTA) {
                    g4_block_add_bit(dec, 0u);
                }
                /* 18-bit key complete */
                if(dec->decode_count_bit == G4_ELP_MIN_BITS) {
                    g4_frames_add(fr, dec->decode_data, dec->decode_count_bit);
                }
                dec->decode_data = 0u;
                dec->decode_count_bit = 0u;
                dec->parser_step = (uint32_t)G4_ELP_STEP_RESET;
            } else {
                dec->parser_step = (uint32_t)G4_ELP_STEP_RESET;
            }
        } else {
            dec->parser_step = (uint32_t)G4_ELP_STEP_RESET;
        }
        break;
    default:
        break;
    }
}

static bool g4_elplast_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                               triada_proto_extra_t* out) {
    g4_elp_state_t st;
    g4_frames_t fr;
    size_t i;

    st.dec.parser_step = (uint32_t)G4_ELP_STEP_RESET;
    st.dec.te_last = 0u;
    st.dec.decode_data = 0u;
    st.dec.decode_count_bit = 0u;
    fr.have = false;
    fr.key = 0u;
    fr.bit_count = 0u;
    fr.repeats = 0u;

    for(i = 0u; i < count; i++) {
        g4_elplast_feed(&st, &fr, g4_elem_level(first_level, i), (uint32_t)d[i]);
    }
    if(!fr.have) {
        return false;
    }
    g4_report(out, G4_ELP_NAME, &fr, G4_ELP_TE_SHORT, G4_ELP_SYNC_RATIO);
    return true;
}

/* ------------------------------------------------------------------ */
/* Group entry                                                          */
/* ------------------------------------------------------------------ */

bool triada_proto_g4_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                             triada_proto_extra_t* out) {
    if(out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if(d == NULL || count == 0u) {
        return false;
    }
    if(g4_linear_analyze(d, count, first_level, out)) {
        return true;
    }
    if(g4_intertechno_analyze(d, count, first_level, out)) {
        return true;
    }
    if(g4_doitrand_analyze(d, count, first_level, out)) {
        return true;
    }
    if(g4_elplast_analyze(d, count, first_level, out)) {
        return true;
    }
    return false;
}
