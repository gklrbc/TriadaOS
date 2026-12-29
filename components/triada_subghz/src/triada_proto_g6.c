/* triada_proto_g6.c - static OOK protocol recognisers, group 6:
 * Somfy Telis, Somfy Keytis, Nice FloR-S.
 *
 * Faithful C11 port of the Momentum firmware decoders
 * (lib/subghz/protocols/somfy_telis.c, somfy_keytis.c, nice_flor_s.c):
 * the edge-by-edge feed() state machines, DURATION_DIFF timing windows,
 * preamble/sync masks, minimum bit counts and the Somfy XOR checksum
 * validation are kept exactly as in the reference; only the Furi transport
 * layer is replaced by a plain walk over the capture list.
 *
 *   Somfy Telis   te_short 640, te_long 1280, te_delta 250, 56 bits.
 *                 Hardware sync 2..12 x (HIGH 4*te / LOW 4*te), software
 *                 sync HIGH 7*te, then Manchester (IEEE: half-bits of TE,
 *                 bit 1 = low->high, bit 0 = high->low), frame ends on a
 *                 LOW >= te_long + te_delta. 4-bit XOR checksum over the
 *                 de-chained frame (nibble 40..43 vs masked nibble XOR).
 *   Somfy Keytis  same timings, 80-bit frame: the first 56 Manchester bits
 *                 are generic.data (reported as key), bits 56..79 go to the
 *                 seed field. The reference checks the CRC of the previously
 *                 accepted frame (generic.data starts at 0, so the first
 *                 frame of a capture always passes) - ported as-is.
 *   Nice FloR-S   te_short 500, te_long 1000, te_delta 300, header LOW
 *                 38*te (+- 38*te_delta), start/stop bits HIGH/LOW 3*te,
 *                 PWM data bits MSB-first (1 = HIGH te_long + LOW te_short,
 *                 0 = HIGH te_short + LOW te_long), 52-bit frames; the
 *                 72-bit "Nice One" parcel (20 extra bits, same coding,
 *                 reported key = first 52 bits, bit_count = 72) is accepted
 *                 exactly like the reference decoder does.
 *
 * Capture convention: element i has level first_level XOR (i & 1),
 * 1 = carrier on (HIGH), 0 = carrier off (LOW). The whole capture is
 * scanned; repeats counts frames identical to the first decoded one.
 *
 * Pure C11: no malloc, no globals, no Furi / ESP-IDF. */

#include "triada_proto_extra.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Shared: Momentum blocks/math.h DURATION_DIFF                         */
/* ------------------------------------------------------------------ */

#define G6_DURATION_DIFF(x, y) (((x) < (y)) ? ((y) - (x)) : ((x) - (y)))

/* ------------------------------------------------------------------ */
/* Shared: Manchester decoder (components/toolbox/manchester_decoder)   */
/* ------------------------------------------------------------------ */

/* ManchesterState */
#define G6_MAN_START1 0u
#define G6_MAN_MID1 1u
#define G6_MAN_MID0 2u
#define G6_MAN_START0 3u

/* ManchesterEvent */
#define G6_MEV_SHORT_LOW 0u
#define G6_MEV_SHORT_HIGH 2u
#define G6_MEV_LONG_LOW 4u
#define G6_MEV_LONG_HIGH 6u
#define G6_MEV_RESET 8u

static const uint8_t g6_man_transitions[4] = {0x01u, 0x91u, 0x9Bu, 0xFBu};

static bool g6_man_advance(uint8_t state, uint8_t event, uint8_t* next_state, bool* data) {
    bool result = false;
    uint8_t new_state;

    if (event == G6_MEV_RESET) {
        new_state = G6_MAN_MID1;
    } else {
        new_state = (uint8_t)((g6_man_transitions[state] >> event) & 0x3u);
        if (new_state == state) {
            new_state = G6_MAN_MID1;
        } else {
            if (new_state == G6_MAN_MID0) {
                if (data != NULL) {
                    *data = false;
                }
                result = true;
            } else if (new_state == G6_MAN_MID1) {
                if (data != NULL) {
                    *data = true;
                }
                result = true;
            }
        }
    }

    *next_state = new_state;
    return result;
}

/* ------------------------------------------------------------------ */
/* Shared: frame collector (first frame + identical repeats, max 255)   */
/* ------------------------------------------------------------------ */

typedef struct {
    bool have;
    uint64_t key;
    uint8_t bit_count;
    uint8_t repeats;
} g6_frames_t;

static void g6_frames_add(g6_frames_t* f, uint64_t data, uint8_t bits) {
    if (!f->have) {
        f->have = true;
        f->key = data;
        f->bit_count = bits;
        f->repeats = 1u;
    } else if (f->key == data && f->bit_count == bits && f->repeats < 255u) {
        f->repeats++;
    }
}

static bool g6_emit(const g6_frames_t* f, const char* name, uint16_t te, uint8_t sync_ratio,
                    triada_proto_extra_t* out) {
    size_t k;
    if (!f->have) {
        return false;
    }
    out->valid = true;
    for (k = 0u; (k < sizeof(out->protocol) - 1u) && (name[k] != '\0'); k++) {
        out->protocol[k] = name[k];
    }
    out->protocol[k] = '\0';
    out->key = f->key;
    out->bit_count = f->bit_count;
    out->te_us = te;
    out->repeats = f->repeats;
    out->sync_ratio = sync_ratio;
    return true;
}

/* ------------------------------------------------------------------ */
/* Shared: Somfy 4-bit XOR checksum (somfy_telis.c / somfy_keytis.c)    */
/* ------------------------------------------------------------------ */

static uint8_t g6_somfy_crc(uint64_t data) {
    uint8_t crc = 0u;
    data &= 0xFFF0FFFFFFFFFFull;
    for (uint8_t i = 0u; i < 56u; i += 8u) {
        crc = (uint8_t)(crc ^ (data >> i) ^ (data >> ((uint32_t)i + 4u)));
    }
    return (uint8_t)(crc & 0xFu);
}

/* ------------------------------------------------------------------ */
/* Somfy Telis (somfy_telis.c)                                          */
/* ------------------------------------------------------------------ */

#define G6_TELIS_NAME "Somfy Telis"
#define G6_TELIS_TE_SHORT 640u
#define G6_TELIS_TE_LONG 1280u
#define G6_TELIS_TE_DELTA 250u
#define G6_TELIS_MIN_COUNT_BIT 56u

typedef enum {
    G6_TELIS_STEP_RESET = 0,
    G6_TELIS_STEP_CHECK_PREAMBULA,
    G6_TELIS_STEP_FOUND_PREAMBULA,
    G6_TELIS_STEP_DECODER_DATA
} g6_telis_step_t;

typedef struct {
    g6_telis_step_t step;
    uint8_t manch;
    uint16_t header_count;
    uint64_t decode_data;
    uint8_t decode_count_bit;
    g6_frames_t frames;
} g6_telis_t;

static void g6_telis_reset(g6_telis_t* inst) {
    inst->step = G6_TELIS_STEP_RESET;
    inst->manch = G6_MAN_MID1; /* manchester_advance(Reset) lands here */
    inst->header_count = 0u;
    inst->decode_data = 0;
    inst->decode_count_bit = 0u;
    inst->frames.have = false;
    inst->frames.key = 0;
    inst->frames.bit_count = 0u;
    inst->frames.repeats = 0u;
}

static void g6_telis_feed(g6_telis_t* inst, bool level, uint32_t duration) {
    uint8_t event = G6_MEV_RESET;

    switch (inst->step) {
    case G6_TELIS_STEP_RESET:
        if (level && G6_DURATION_DIFF(duration, G6_TELIS_TE_SHORT * 4u) <
                         G6_TELIS_TE_DELTA * 4u) {
            inst->step = G6_TELIS_STEP_FOUND_PREAMBULA;
            inst->header_count++;
        }
        break;
    case G6_TELIS_STEP_FOUND_PREAMBULA:
        if ((!level) && (G6_DURATION_DIFF(duration, G6_TELIS_TE_SHORT * 4u) <
                         G6_TELIS_TE_DELTA * 4u)) {
            inst->step = G6_TELIS_STEP_CHECK_PREAMBULA;
        } else {
            inst->header_count = 0u;
            inst->step = G6_TELIS_STEP_RESET;
        }
        break;
    case G6_TELIS_STEP_CHECK_PREAMBULA:
        if (level) {
            if (G6_DURATION_DIFF(duration, G6_TELIS_TE_SHORT * 4u) <
                G6_TELIS_TE_DELTA * 4u) {
                inst->step = G6_TELIS_STEP_FOUND_PREAMBULA;
                inst->header_count++;
            } else if ((inst->header_count > 1u) &&
                       (G6_DURATION_DIFF(duration, G6_TELIS_TE_SHORT * 7u) <
                        G6_TELIS_TE_DELTA * 4u)) {
                inst->step = G6_TELIS_STEP_DECODER_DATA;
                inst->decode_data = 0;
                inst->decode_count_bit = 0u;
                inst->header_count = 0u;
                (void)g6_man_advance(inst->manch, G6_MEV_RESET, &inst->manch, NULL);
                (void)g6_man_advance(inst->manch, G6_MEV_LONG_HIGH, &inst->manch, NULL);
            }
        }
        break;
    case G6_TELIS_STEP_DECODER_DATA:
        if (!level) {
            if (G6_DURATION_DIFF(duration, G6_TELIS_TE_SHORT) < G6_TELIS_TE_DELTA) {
                event = G6_MEV_SHORT_LOW;
            } else if (G6_DURATION_DIFF(duration, G6_TELIS_TE_LONG) < G6_TELIS_TE_DELTA) {
                event = G6_MEV_LONG_LOW;
            } else if (duration >= (G6_TELIS_TE_LONG + G6_TELIS_TE_DELTA)) {
                if (inst->decode_count_bit == G6_TELIS_MIN_COUNT_BIT) {
                    /* check crc */
                    uint64_t data_tmp = inst->decode_data ^ (inst->decode_data >> 8);
                    if (((data_tmp >> 40) & 0xFu) == g6_somfy_crc(data_tmp)) {
                        g6_frames_add(&inst->frames, inst->decode_data,
                                      (uint8_t)G6_TELIS_MIN_COUNT_BIT);
                    }
                }
                inst->decode_data = 0;
                inst->decode_count_bit = 0u;
                (void)g6_man_advance(inst->manch, G6_MEV_RESET, &inst->manch, NULL);
                (void)g6_man_advance(inst->manch, G6_MEV_LONG_HIGH, &inst->manch, NULL);
                inst->step = G6_TELIS_STEP_RESET;
            } else {
                inst->step = G6_TELIS_STEP_RESET;
            }
        } else {
            if (G6_DURATION_DIFF(duration, G6_TELIS_TE_SHORT) < G6_TELIS_TE_DELTA) {
                event = G6_MEV_SHORT_HIGH;
            } else if (G6_DURATION_DIFF(duration, G6_TELIS_TE_LONG) < G6_TELIS_TE_DELTA) {
                event = G6_MEV_LONG_HIGH;
            } else {
                inst->step = G6_TELIS_STEP_RESET;
            }
        }
        if (event != G6_MEV_RESET) {
            bool data = false;
            if (g6_man_advance(inst->manch, event, &inst->manch, &data)) {
                inst->decode_data = (inst->decode_data << 1) | (data ? 1u : 0u);
                inst->decode_count_bit++;
            }
        }
        break;
    default:
        inst->step = G6_TELIS_STEP_RESET;
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Somfy Keytis (somfy_keytis.c)                                        */
/* ------------------------------------------------------------------ */

#define G6_KEYTIS_NAME "Somfy Keytis"
#define G6_KEYTIS_TE_SHORT 640u
#define G6_KEYTIS_TE_LONG 1280u
#define G6_KEYTIS_TE_DELTA 250u
#define G6_KEYTIS_MIN_COUNT_BIT 80u
#define G6_KEYTIS_DATA_BITS 56u

typedef enum {
    G6_KEYTIS_STEP_RESET = 0,
    G6_KEYTIS_STEP_CHECK_PREAMBULA,
    G6_KEYTIS_STEP_FOUND_PREAMBULA,
    G6_KEYTIS_STEP_DECODER_DATA
} g6_keytis_step_t;

typedef struct {
    g6_keytis_step_t step;
    uint8_t manch;
    uint16_t header_count;
    uint64_t decode_data;    /* first 56 Manchester bits */
    uint64_t seed;           /* Manchester bits 56..79 */
    uint8_t decode_count_bit;
    uint64_t generic_data;   /* generic.data of the previously accepted frame */
    g6_frames_t frames;
} g6_keytis_t;

static void g6_keytis_reset(g6_keytis_t* inst) {
    inst->step = G6_KEYTIS_STEP_RESET;
    inst->manch = G6_MAN_MID1;
    inst->header_count = 0u;
    inst->decode_data = 0;
    inst->seed = 0;
    inst->decode_count_bit = 0u;
    inst->generic_data = 0; /* reference leaves this to malloc()ed memory; 0 is the benign value */
    inst->frames.have = false;
    inst->frames.key = 0;
    inst->frames.bit_count = 0u;
    inst->frames.repeats = 0u;
}

static void g6_keytis_feed(g6_keytis_t* inst, bool level, uint32_t duration) {
    uint8_t event = G6_MEV_RESET;

    switch (inst->step) {
    case G6_KEYTIS_STEP_RESET:
        if (level && G6_DURATION_DIFF(duration, G6_KEYTIS_TE_SHORT * 4u) <
                         G6_KEYTIS_TE_DELTA * 4u) {
            inst->step = G6_KEYTIS_STEP_FOUND_PREAMBULA;
            inst->header_count++;
        }
        break;
    case G6_KEYTIS_STEP_FOUND_PREAMBULA:
        if ((!level) && (G6_DURATION_DIFF(duration, G6_KEYTIS_TE_SHORT * 4u) <
                         G6_KEYTIS_TE_DELTA * 4u)) {
            inst->step = G6_KEYTIS_STEP_CHECK_PREAMBULA;
        } else {
            inst->header_count = 0u;
            inst->step = G6_KEYTIS_STEP_RESET;
        }
        break;
    case G6_KEYTIS_STEP_CHECK_PREAMBULA:
        if (level) {
            if (G6_DURATION_DIFF(duration, G6_KEYTIS_TE_SHORT * 4u) <
                G6_KEYTIS_TE_DELTA * 4u) {
                inst->step = G6_KEYTIS_STEP_FOUND_PREAMBULA;
                inst->header_count++;
            } else if ((inst->header_count > 1u) &&
                       (G6_DURATION_DIFF(duration, G6_KEYTIS_TE_SHORT * 7u) <
                        G6_KEYTIS_TE_DELTA * 4u)) {
                inst->step = G6_KEYTIS_STEP_DECODER_DATA;
                inst->decode_data = 0;
                inst->decode_count_bit = 0u;
                inst->seed = 0;
                inst->header_count = 0u;
                (void)g6_man_advance(inst->manch, G6_MEV_RESET, &inst->manch, NULL);
                (void)g6_man_advance(inst->manch, G6_MEV_LONG_HIGH, &inst->manch, NULL);
            }
        }
        break;
    case G6_KEYTIS_STEP_DECODER_DATA:
        if (!level) {
            if (G6_DURATION_DIFF(duration, G6_KEYTIS_TE_SHORT) < G6_KEYTIS_TE_DELTA) {
                event = G6_MEV_SHORT_LOW;
            } else if (G6_DURATION_DIFF(duration, G6_KEYTIS_TE_LONG) < G6_KEYTIS_TE_DELTA) {
                event = G6_MEV_LONG_LOW;
            } else if (duration >= (G6_KEYTIS_TE_LONG + G6_KEYTIS_TE_DELTA)) {
                if (inst->decode_count_bit == G6_KEYTIS_MIN_COUNT_BIT) {
                    /* check crc: the reference validates the previously
                     * accepted frame here (generic.data), ported as-is */
                    uint64_t data_tmp = inst->generic_data ^ (inst->generic_data >> 8);
                    if (((data_tmp >> 40) & 0xFu) == g6_somfy_crc(data_tmp)) {
                        inst->generic_data = inst->decode_data;
                        g6_frames_add(&inst->frames, inst->decode_data,
                                      (uint8_t)G6_KEYTIS_MIN_COUNT_BIT);
                    }
                }
                inst->decode_data = 0;
                inst->decode_count_bit = 0u;
                (void)g6_man_advance(inst->manch, G6_MEV_RESET, &inst->manch, NULL);
                (void)g6_man_advance(inst->manch, G6_MEV_LONG_HIGH, &inst->manch, NULL);
                inst->step = G6_KEYTIS_STEP_RESET;
            } else {
                inst->step = G6_KEYTIS_STEP_RESET;
            }
        } else {
            if (G6_DURATION_DIFF(duration, G6_KEYTIS_TE_SHORT) < G6_KEYTIS_TE_DELTA) {
                event = G6_MEV_SHORT_HIGH;
            } else if (G6_DURATION_DIFF(duration, G6_KEYTIS_TE_LONG) < G6_KEYTIS_TE_DELTA) {
                event = G6_MEV_LONG_HIGH;
            } else {
                inst->step = G6_KEYTIS_STEP_RESET;
            }
        }
        if (event != G6_MEV_RESET) {
            bool data = false;
            if (g6_man_advance(inst->manch, event, &inst->manch, &data)) {
                if (inst->decode_count_bit < G6_KEYTIS_DATA_BITS) {
                    inst->decode_data = (inst->decode_data << 1) | (data ? 1u : 0u);
                } else {
                    inst->seed = (inst->seed << 1) | (data ? 1u : 0u);
                }
                inst->decode_count_bit++;
            }
        }
        break;
    default:
        inst->step = G6_KEYTIS_STEP_RESET;
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Nice FloR-S (nice_flor_s.c)                                          */
/* ------------------------------------------------------------------ */

#define G6_FLOR_S_NAME "Nice FloR-S"
#define G6_FLOR_S_TE_SHORT 500u
#define G6_FLOR_S_TE_LONG 1000u
#define G6_FLOR_S_TE_DELTA 300u
#define G6_FLOR_S_MIN_COUNT_BIT 52u
#define G6_FLOR_S_ONE_COUNT_BIT 72u

typedef enum {
    G6_FLOR_STEP_RESET = 0,
    G6_FLOR_STEP_CHECK_HEADER,
    G6_FLOR_STEP_FOUND_HEADER,
    G6_FLOR_STEP_SAVE_DURATION,
    G6_FLOR_STEP_CHECK_DURATION
} g6_flor_step_t;

typedef struct {
    g6_flor_step_t step;
    uint32_t te_last;
    uint64_t decode_data;
    uint8_t decode_count_bit;
    uint64_t data_2;
    g6_frames_t frames;
} g6_flor_t;

static void g6_flor_reset(g6_flor_t* inst) {
    inst->step = G6_FLOR_STEP_RESET;
    inst->te_last = 0u;
    inst->decode_data = 0;
    inst->decode_count_bit = 0u;
    inst->data_2 = 0;
    inst->frames.have = false;
    inst->frames.key = 0;
    inst->frames.bit_count = 0u;
    inst->frames.repeats = 0u;
}

static void g6_flor_feed(g6_flor_t* inst, bool level, uint32_t duration) {
    switch (inst->step) {
    case G6_FLOR_STEP_RESET:
        if ((!level) && (G6_DURATION_DIFF(duration, G6_FLOR_S_TE_SHORT * 38u) <
                         G6_FLOR_S_TE_DELTA * 38u)) {
            /* Found start header Nice Flor-S */
            inst->step = G6_FLOR_STEP_CHECK_HEADER;
        }
        break;
    case G6_FLOR_STEP_CHECK_HEADER:
        if ((level) && (G6_DURATION_DIFF(duration, G6_FLOR_S_TE_SHORT * 3u) <
                        G6_FLOR_S_TE_DELTA * 3u)) {
            /* Found next header Nice Flor-S */
            inst->step = G6_FLOR_STEP_FOUND_HEADER;
        } else {
            inst->step = G6_FLOR_STEP_RESET;
        }
        break;
    case G6_FLOR_STEP_FOUND_HEADER:
        if ((!level) && (G6_DURATION_DIFF(duration, G6_FLOR_S_TE_SHORT * 3u) <
                         G6_FLOR_S_TE_DELTA * 3u)) {
            /* Found header Nice Flor-S */
            inst->step = G6_FLOR_STEP_SAVE_DURATION;
            inst->decode_data = 0;
            inst->decode_count_bit = 0u;
        } else {
            inst->step = G6_FLOR_STEP_RESET;
        }
        break;
    case G6_FLOR_STEP_SAVE_DURATION:
        if (level) {
            if (G6_DURATION_DIFF(duration, G6_FLOR_S_TE_SHORT * 3u) < G6_FLOR_S_TE_DELTA) {
                /* Found STOP bit */
                inst->step = G6_FLOR_STEP_RESET;
                if ((inst->decode_count_bit == G6_FLOR_S_MIN_COUNT_BIT) ||
                    (inst->decode_count_bit == G6_FLOR_S_ONE_COUNT_BIT)) {
                    uint64_t frame = inst->data_2;
                    inst->data_2 = inst->decode_data;
                    inst->decode_data = frame;
                    g6_frames_add(&inst->frames, frame, inst->decode_count_bit);
                }
                break;
            } else {
                /* save interval */
                inst->te_last = duration;
                inst->step = G6_FLOR_STEP_CHECK_DURATION;
            }
        }
        break;
    case G6_FLOR_STEP_CHECK_DURATION:
        if (!level) {
            if ((G6_DURATION_DIFF(inst->te_last, G6_FLOR_S_TE_SHORT) < G6_FLOR_S_TE_DELTA) &&
                (G6_DURATION_DIFF(duration, G6_FLOR_S_TE_LONG) < G6_FLOR_S_TE_DELTA)) {
                /* add bit 0 */
                inst->decode_data = (inst->decode_data << 1);
                inst->decode_count_bit++;
                inst->step = G6_FLOR_STEP_SAVE_DURATION;
            } else if ((G6_DURATION_DIFF(inst->te_last, G6_FLOR_S_TE_LONG) <
                        G6_FLOR_S_TE_DELTA) &&
                       (G6_DURATION_DIFF(duration, G6_FLOR_S_TE_SHORT) < G6_FLOR_S_TE_DELTA)) {
                /* add bit 1 */
                inst->decode_data = (inst->decode_data << 1) | 1u;
                inst->decode_count_bit++;
                inst->step = G6_FLOR_STEP_SAVE_DURATION;
            } else {
                inst->step = G6_FLOR_STEP_RESET;
            }
        } else {
            inst->step = G6_FLOR_STEP_RESET;
        }
        if (inst->decode_count_bit == G6_FLOR_S_MIN_COUNT_BIT) {
            inst->data_2 = inst->decode_data;
            inst->decode_data = 0;
        }
        break;
    default:
        inst->step = G6_FLOR_STEP_RESET;
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Group entry point                                                    */
/* ------------------------------------------------------------------ */

bool triada_proto_g6_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                             triada_proto_extra_t* out) {
    g6_telis_t telis;
    g6_keytis_t keytis;
    g6_flor_t flor;
    size_t i;

    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (d == NULL || count == 0u) {
        return false;
    }

    /* Three independent decoder instances fed the same edge stream, exactly
     * like three Momentum decoder instances would be. */
    g6_telis_reset(&telis);
    g6_keytis_reset(&keytis);
    g6_flor_reset(&flor);

    for (i = 0u; i < count; i++) {
        bool level = (((first_level ^ (uint8_t)(i & 1u)) & 1u) != 0u);
        uint32_t duration = (uint32_t)d[i];
        g6_telis_feed(&telis, level, duration);
        g6_keytis_feed(&keytis, level, duration);
        g6_flor_feed(&flor, level, duration);
    }

    /* Protocols tried in group order; the first one with any valid frame
     * wins. sync_ratio = header/sync element width in TE units (Somfy hw
     * sync 4*TE, FloR-S header 38*TE). */
    if (g6_emit(&telis.frames, G6_TELIS_NAME, (uint16_t)G6_TELIS_TE_SHORT, 4u, out)) {
        return true;
    }
    if (g6_emit(&keytis.frames, G6_KEYTIS_NAME, (uint16_t)G6_KEYTIS_TE_SHORT, 4u, out)) {
        return true;
    }
    if (g6_emit(&flor.frames, G6_FLOR_S_NAME, (uint16_t)G6_FLOR_S_TE_SHORT, 38u, out)) {
        return true;
    }
    return false;
}
