/* triada_proto_g2.c - Sub-GHz extra protocol group 2 (pure C11).
 *
 * Faithful ports of four Momentum lib/subghz/protocols OOK decoders:
 *   CAME Atomo    (came_atomo.c)     "CAME Atomo"    Manchester, 62 bits,
 *                                                 te_short 600, te_long 1200,
 *                                                 te_delta 250
 *   CAME TWEE     (came_twee.c)      "CAME TWEE"     Manchester, 54 bits,
 *                                                 te_short 500, te_long 1000,
 *                                                 te_delta 250
 *   Faac SLH      (faac_slh.c)       "Faac SLH"      PWM, 64 bits,
 *                                                 te_short 255, te_long 595,
 *                                                 te_delta 100
 *   Alutech AT-4N (alutech_at_4n.c)  "Alutech AT-4N" PWM, 72 bits (64 data +
 *                                                 8 crc), te_short 400,
 *                                                 te_long 800, te_delta 140
 *
 * Each protocol is the reference edge-by-edge feed() state machine, including
 * the DURATION_DIFF timing tolerances, header/preamble handling, minimum bit
 * counts, bit order and the frame-end conditions that gate the decoder
 * callback (generic.data / generic.data_count_bit). The Manchester protocols
 * use an exact port of components/toolbox/manchester_decoder.c (transition
 * table, reset state Mid1, data on entry into Mid0/Mid1, decoder pushes the
 * inverted bit). Rolling-code payloads (Atomo/Twee XOR tables, Faac keeloq,
 * Alutech rainbow table) are decrypted after the callback in the reference
 * and need keystores, so they are out of scope here: this analyzer reports
 * the raw decoded frame exactly as the reference callback would receive it.
 *
 * Capture convention (see triada_proto_extra.h): duration i carries level
 * first_level XOR (i & 1), 1 = carrier on. The whole capture is scanned and
 * identical repeats of the first decoded frame are counted.
 */

#include "triada_proto_extra.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Reference blocks/math.h DURATION_DIFF. */
#define TG2_DURATION_DIFF(x, y) (((x) < (y)) ? ((y) - (x)) : ((x) - (y)))

/* ------------------------------------------------------------------ */
/* Manchester decoder (components/toolbox/manchester_decoder.c)       */
/* ------------------------------------------------------------------ */

#define TG2_MAN_EV_SHORT_LOW 0u
#define TG2_MAN_EV_SHORT_HIGH 2u
#define TG2_MAN_EV_LONG_LOW 4u
#define TG2_MAN_EV_LONG_HIGH 6u
#define TG2_MAN_EV_RESET 8u

enum {
    TG2_MAN_ST_START1 = 0,
    TG2_MAN_ST_MID1 = 1,
    TG2_MAN_ST_MID0 = 2,
    TG2_MAN_ST_START0 = 3
};

/* Exact port of manchester_advance(): state table + data on transition into
 * Mid0 (data=false) / Mid1 (data=true); new_state == state rewinds to the
 * reset state Mid1 without producing data. */
static bool tg2_man_advance(uint8_t state, uint8_t event, uint8_t* next_state, bool* data) {
    bool result = false;
    uint8_t new_state;
    /* transitions[] indexed by state, 2-bit field selected by event. */
    static const uint8_t k_trans[4] = { 0x01u, 0x91u, 0x9Bu, 0xFBu };

    if (event == TG2_MAN_EV_RESET) {
        new_state = TG2_MAN_ST_MID1;
    } else {
        new_state = (uint8_t)((k_trans[state] >> event) & 0x3u);
        if (new_state == state) {
            new_state = TG2_MAN_ST_MID1;
        } else {
            if (new_state == TG2_MAN_ST_MID0) {
                if (data != NULL) {
                    *data = false;
                }
                result = true;
            } else if (new_state == TG2_MAN_ST_MID1) {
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
/* Frame accumulator: first frame + identical-repeat count            */
/* ------------------------------------------------------------------ */

typedef struct {
    bool have;
    uint64_t key;
    uint8_t bit_count;
    uint8_t repeats;
    uint32_t header_us; /* nominal header/sync length of the first frame */
} tg2_acc_t;

static void tg2_acc_frame(tg2_acc_t* acc, uint64_t key, uint8_t bits, uint32_t header_us) {
    if (!acc->have) {
        acc->have = true;
        acc->key = key;
        acc->bit_count = bits;
        acc->repeats = 1u;
        acc->header_us = header_us;
    } else if ((acc->key == key) && (acc->bit_count == bits)) {
        if (acc->repeats < 255u) {
            acc->repeats++;
        }
    }
}

static bool tg2_report(triada_proto_extra_t* out, const tg2_acc_t* acc, const char* name,
                       uint16_t te_short) {
    size_t i;
    uint64_t key;
    uint32_t ratio;

    for (i = 0; (i + 1u) < sizeof(out->protocol) && name[i] != '\0'; i++) {
        out->protocol[i] = name[i];
    }
    out->protocol[i] = '\0';

    key = acc->key;
    if (acc->bit_count < 64u) {
        key &= ((uint64_t)1 << acc->bit_count) - 1u;
    }

    out->valid = true;
    out->key = key;
    out->bit_count = acc->bit_count;
    out->te_us = te_short;
    out->repeats = acc->repeats;
    ratio = ((acc->header_us + ((uint32_t)te_short / 2u)) / (uint32_t)te_short);
    out->sync_ratio = (ratio > 255u) ? 255u : (uint8_t)ratio;
    return true;
}

/* ------------------------------------------------------------------ */
/* CAME Atomo (came_atomo.c)                                          */
/* ------------------------------------------------------------------ */

static bool tg2_scan_came_atomo(const uint16_t* d, size_t count, uint8_t fl, tg2_acc_t* acc) {
    /* te_short 600, te_long 1200, te_delta 250, 62 bits.
     * Header: LOW 10*te_long (TOP44RBN) or LOW 60*te_long (TOP42R/TOP44R).
     * Frame end: LOW >= 2*te_long + te_delta; Manchester, inverted bits. */
    const uint16_t te_short = 600u;
    const uint16_t te_long = 1200u;
    const uint16_t te_delta = 250u;
    const uint8_t min_bits = 62u;

    uint32_t parser_step = 0u;
    uint64_t decode_data = 0u;
    uint8_t decode_count_bit = 0u;
    uint8_t man = TG2_MAN_ST_MID1;
    uint32_t header_us = 0u;
    size_t i;

    for (i = 0; i < count; i++) {
        bool level = ((((uint32_t)fl ^ (uint32_t)(i & 1u))) & 1u) != 0u;
        uint32_t duration = (uint32_t)d[i];
        uint8_t event = TG2_MAN_EV_RESET;

        switch (parser_step) {
        case 0u: /* CameAtomoDecoderStepReset */
            if ((!level) &&
                ((TG2_DURATION_DIFF(duration, (uint32_t)te_long * 10u) <
                  (uint32_t)te_delta * 20u) ||
                 (TG2_DURATION_DIFF(duration, (uint32_t)te_long * 60u) <
                  (uint32_t)te_delta * 40u))) {
                parser_step = 1u;
                decode_data = 0u;
                decode_count_bit = 1u;
                header_us = (TG2_DURATION_DIFF(duration, (uint32_t)te_long * 10u) <
                             (uint32_t)te_delta * 20u)
                                ? (uint32_t)te_long * 10u
                                : (uint32_t)te_long * 60u;
                (void)tg2_man_advance(man, TG2_MAN_EV_RESET, &man, NULL);
                (void)tg2_man_advance(man, TG2_MAN_EV_SHORT_LOW, &man, NULL);
            }
            break;
        case 1u: /* CameAtomoDecoderStepDecoderData */
            if (!level) {
                if (TG2_DURATION_DIFF(duration, te_short) < te_delta) {
                    event = TG2_MAN_EV_SHORT_LOW;
                } else if (TG2_DURATION_DIFF(duration, te_long) < te_delta) {
                    event = TG2_MAN_EV_LONG_LOW;
                } else if (duration >= ((uint32_t)te_long * 2u + (uint32_t)te_delta)) {
                    if (decode_count_bit == min_bits) {
                        tg2_acc_frame(acc, decode_data, decode_count_bit, header_us);
                    }
                    decode_data = 0u;
                    decode_count_bit = 1u;
                    (void)tg2_man_advance(man, TG2_MAN_EV_RESET, &man, NULL);
                    (void)tg2_man_advance(man, TG2_MAN_EV_SHORT_LOW, &man, NULL);
                } else {
                    parser_step = 0u;
                }
            } else {
                if (TG2_DURATION_DIFF(duration, te_short) < te_delta) {
                    event = TG2_MAN_EV_SHORT_HIGH;
                } else if (TG2_DURATION_DIFF(duration, te_long) < te_delta) {
                    event = TG2_MAN_EV_LONG_HIGH;
                } else {
                    parser_step = 0u;
                }
            }
            if (event != TG2_MAN_EV_RESET) {
                bool data = false;
                if (tg2_man_advance(man, event, &man, &data)) {
                    /* decode_data = (decode_data << 1) | !data */
                    decode_data = (decode_data << 1) | (uint64_t)(data ? 0ull : 1ull);
                    decode_count_bit++;
                }
            }
            break;
        default:
            break;
        }
    }
    return acc->have;
}

/* ------------------------------------------------------------------ */
/* CAME TWEE (came_twee.c)                                            */
/* ------------------------------------------------------------------ */

static bool tg2_scan_came_twee(const uint16_t* d, size_t count, uint8_t fl, tg2_acc_t* acc) {
    /* te_short 500, te_long 1000, te_delta 250, 54 bits.
     * Header: LOW 51*te_long. Frame end: LOW >= 2*te_long + te_delta.
     * Manchester, inverted bits; the header pre-feeds LL,LH,SL. */
    const uint16_t te_short = 500u;
    const uint16_t te_long = 1000u;
    const uint16_t te_delta = 250u;
    const uint8_t min_bits = 54u;

    uint32_t parser_step = 0u;
    uint64_t decode_data = 0u;
    uint8_t decode_count_bit = 0u;
    uint8_t man = TG2_MAN_ST_MID1;
    uint32_t header_us = 0u;
    size_t i;

    for (i = 0; i < count; i++) {
        bool level = ((((uint32_t)fl ^ (uint32_t)(i & 1u))) & 1u) != 0u;
        uint32_t duration = (uint32_t)d[i];
        uint8_t event = TG2_MAN_EV_RESET;

        switch (parser_step) {
        case 0u: /* CameTweeDecoderStepReset */
            if ((!level) && (TG2_DURATION_DIFF(duration, (uint32_t)te_long * 51u) <
                             (uint32_t)te_delta * 20u)) {
                parser_step = 1u;
                decode_data = 0u;
                decode_count_bit = 0u;
                header_us = (uint32_t)te_long * 51u;
                (void)tg2_man_advance(man, TG2_MAN_EV_RESET, &man, NULL);
                (void)tg2_man_advance(man, TG2_MAN_EV_LONG_LOW, &man, NULL);
                (void)tg2_man_advance(man, TG2_MAN_EV_LONG_HIGH, &man, NULL);
                (void)tg2_man_advance(man, TG2_MAN_EV_SHORT_LOW, &man, NULL);
            }
            break;
        case 1u: /* CameTweeDecoderStepDecoderData */
            if (!level) {
                if (TG2_DURATION_DIFF(duration, te_short) < te_delta) {
                    event = TG2_MAN_EV_SHORT_LOW;
                } else if (TG2_DURATION_DIFF(duration, te_long) < te_delta) {
                    event = TG2_MAN_EV_LONG_LOW;
                } else if (duration >= ((uint32_t)te_long * 2u + (uint32_t)te_delta)) {
                    if (decode_count_bit == min_bits) {
                        tg2_acc_frame(acc, decode_data, decode_count_bit, header_us);
                    }
                    decode_data = 0u;
                    decode_count_bit = 0u;
                    (void)tg2_man_advance(man, TG2_MAN_EV_RESET, &man, NULL);
                    (void)tg2_man_advance(man, TG2_MAN_EV_LONG_LOW, &man, NULL);
                    (void)tg2_man_advance(man, TG2_MAN_EV_LONG_HIGH, &man, NULL);
                    (void)tg2_man_advance(man, TG2_MAN_EV_SHORT_LOW, &man, NULL);
                } else {
                    parser_step = 0u;
                }
            } else {
                if (TG2_DURATION_DIFF(duration, te_short) < te_delta) {
                    event = TG2_MAN_EV_SHORT_HIGH;
                } else if (TG2_DURATION_DIFF(duration, te_long) < te_delta) {
                    event = TG2_MAN_EV_LONG_HIGH;
                } else {
                    parser_step = 0u;
                }
            }
            if (event != TG2_MAN_EV_RESET) {
                bool data = false;
                if (tg2_man_advance(man, event, &man, &data)) {
                    decode_data = (decode_data << 1) | (uint64_t)(data ? 0ull : 1ull);
                    decode_count_bit++;
                }
            }
            break;
        default:
            break;
        }
    }
    return acc->have;
}

/* ------------------------------------------------------------------ */
/* Faac SLH (faac_slh.c)                                              */
/* ------------------------------------------------------------------ */

static bool tg2_scan_faac_slh(const uint16_t* d, size_t count, uint8_t fl, tg2_acc_t* acc) {
    /* te_short 255, te_long 595, te_delta 100, 64 bits.
     * Preamble: HIGH 2*te_long then LOW 2*te_long. Bits: 1 = HIGH te_long +
     * LOW te_short, 0 = HIGH te_short + LOW te_long. Frame end: HIGH >=
     * 3*te_short + te_delta (the next frame's preamble HIGH flushes the
     * previous frame, exactly as in the reference). */
    const uint16_t te_short = 255u;
    const uint16_t te_long = 595u;
    const uint16_t te_delta = 100u;
    const uint8_t min_bits = 64u;

    uint32_t parser_step = 0u;
    uint32_t te_last = 0u;
    uint64_t decode_data = 0u;
    uint8_t decode_count_bit = 0u;
    uint32_t header_us = 0u;
    size_t i;

    for (i = 0; i < count; i++) {
        bool level = ((((uint32_t)fl ^ (uint32_t)(i & 1u))) & 1u) != 0u;
        uint32_t duration = (uint32_t)d[i];

        switch (parser_step) {
        case 0u: /* FaacSLHDecoderStepReset */
            if ((level) && (TG2_DURATION_DIFF(duration, (uint32_t)te_long * 2u) <
                            (uint32_t)te_delta * 3u)) {
                parser_step = 1u;
            }
            break;
        case 1u: /* FaacSLHDecoderStepFoundPreambula */
            if ((!level) && (TG2_DURATION_DIFF(duration, (uint32_t)te_long * 2u) <
                             (uint32_t)te_delta * 3u)) {
                parser_step = 2u;
                decode_data = 0u;
                decode_count_bit = 0u;
                header_us = (uint32_t)te_long * 2u;
            } else {
                parser_step = 0u;
            }
            break;
        case 2u: /* FaacSLHDecoderStepSaveDuration */
            if (level) {
                if (duration >= ((uint32_t)te_short * 3u + (uint32_t)te_delta)) {
                    parser_step = 1u;
                    if (decode_count_bit == min_bits) {
                        tg2_acc_frame(acc, decode_data, decode_count_bit, header_us);
                    }
                    decode_data = 0u;
                    decode_count_bit = 0u;
                } else {
                    te_last = duration;
                    parser_step = 3u;
                }
            } else {
                parser_step = 0u;
            }
            break;
        case 3u: /* FaacSLHDecoderStepCheckDuration */
            if (!level) {
                if ((TG2_DURATION_DIFF(te_last, te_short) < te_delta) &&
                    (TG2_DURATION_DIFF(duration, te_long) < te_delta)) {
                    decode_data = (decode_data << 1) | 0ull;
                    decode_count_bit++;
                    parser_step = 2u;
                } else if ((TG2_DURATION_DIFF(te_last, te_long) < te_delta) &&
                           (TG2_DURATION_DIFF(duration, te_short) < te_delta)) {
                    decode_data = (decode_data << 1) | 1ull;
                    decode_count_bit++;
                    parser_step = 2u;
                } else {
                    parser_step = 0u;
                }
            } else {
                parser_step = 0u;
            }
            break;
        default:
            break;
        }
    }
    return acc->have;
}

/* ------------------------------------------------------------------ */
/* Alutech AT-4N (alutech_at_4n.c)                                    */
/* ------------------------------------------------------------------ */

static bool tg2_scan_alutech_at_4n(const uint16_t* d, size_t count, uint8_t fl,
                                   tg2_acc_t* acc) {
    /* te_short 400, te_long 800, te_delta 140, 72 bits (64 data + 8 crc).
     * Preamble: >= 10 short HIGH/LOW pairs, then LOW 10*te_short arms the
     * frame. Bits: 1 = HIGH te_short + LOW te_long, 0 = HIGH te_long +
     * LOW te_short. Frame end: LOW >= 2*te_short + te_delta adds the last
     * bit; the callback receives generic.data (first 64 bits) and the
     * trailing 8 crc bits, and skips a consecutive identical frame. */
    const uint16_t te_short = 400u;
    const uint16_t te_long = 800u;
    const uint16_t te_delta = 140u;
    const uint8_t min_bits = 72u;

    uint32_t parser_step = 0u;
    uint32_t te_last = 0u;
    uint64_t decode_data = 0u;
    uint8_t decode_count_bit = 0u;
    uint64_t data_2 = 0u;      /* generic.data_2: first 64 decoded bits */
    uint64_t generic_data = 0u; /* generic.data: last delivered frame */
    uint16_t header_count = 0u;
    uint32_t header_us = 0u;
    size_t i;

    for (i = 0; i < count; i++) {
        bool level = ((((uint32_t)fl ^ (uint32_t)(i & 1u))) & 1u) != 0u;
        uint32_t duration = (uint32_t)d[i];

        switch (parser_step) {
        case 0u: /* Alutech_at_4nDecoderStepReset */
            if ((level) && (TG2_DURATION_DIFF(duration, te_short) < te_delta)) {
                parser_step = 1u;
                header_count++;
            }
            break;
        case 1u: /* Alutech_at_4nDecoderStepCheckPreambula */
            if ((!level) && (TG2_DURATION_DIFF(duration, te_short) < te_delta)) {
                parser_step = 0u;
                break;
            }
            if ((header_count > 9u) && (TG2_DURATION_DIFF(duration, (uint32_t)te_short * 10u) <
                                         (uint32_t)te_delta * 10u)) {
                parser_step = 2u;
                decode_data = 0u;
                decode_count_bit = 0u;
                header_us = (uint32_t)te_short * 10u;
            } else {
                parser_step = 0u;
                header_count = 0u;
            }
            break;
        case 2u: /* Alutech_at_4nDecoderStepSaveDuration */
            if (level) {
                te_last = duration;
                parser_step = 3u;
            }
            break;
        case 3u: /* Alutech_at_4nDecoderStepCheckDuration */
            if (!level) {
                if (duration >= ((uint32_t)te_short * 2u + (uint32_t)te_delta)) {
                    /* add the last bit, then close the frame */
                    if (TG2_DURATION_DIFF(te_last, te_short) < te_delta) {
                        decode_data = (decode_data << 1) | 1ull;
                        decode_count_bit++;
                    } else if (TG2_DURATION_DIFF(te_last, te_long) < (uint32_t)te_delta * 2u) {
                        decode_data = (decode_data << 1) | 0ull;
                        decode_count_bit++;
                    }
                    parser_step = 0u;
                    if (decode_count_bit == min_bits) {
                        if (generic_data != data_2) {
                            generic_data = data_2;
                            tg2_acc_frame(acc, generic_data, min_bits, header_us);
                        }
                        decode_data = 0u;
                        decode_count_bit = 0u;
                        header_count = 0u;
                    }
                } else if ((TG2_DURATION_DIFF(te_last, te_short) < te_delta) &&
                           (TG2_DURATION_DIFF(duration, te_long) < (uint32_t)te_delta * 2u)) {
                    decode_data = (decode_data << 1) | 1ull;
                    decode_count_bit++;
                    if (decode_count_bit == 64u) {
                        data_2 = decode_data;
                        decode_data = 0u;
                    }
                    parser_step = 2u;
                } else if ((TG2_DURATION_DIFF(te_last, te_long) < (uint32_t)te_delta * 2u) &&
                           (TG2_DURATION_DIFF(duration, te_short) < te_delta)) {
                    decode_data = (decode_data << 1) | 0ull;
                    decode_count_bit++;
                    if (decode_count_bit == 64u) {
                        data_2 = decode_data;
                        decode_data = 0u;
                    }
                    parser_step = 2u;
                } else {
                    parser_step = 0u;
                    header_count = 0u;
                }
            } else {
                parser_step = 0u;
                header_count = 0u;
            }
            break;
        default:
            break;
        }
    }
    return acc->have;
}

/* ------------------------------------------------------------------ */
/* Group entry point                                                  */
/* ------------------------------------------------------------------ */

bool triada_proto_g2_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                             triada_proto_extra_t* out) {
    tg2_acc_t acc;

    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if ((d == NULL) || (count == 0u)) {
        return false;
    }

    /* Tried in the group order; the first protocol with any valid frame wins. */

    memset(&acc, 0, sizeof(acc));
    if (tg2_scan_came_atomo(d, count, first_level, &acc)) {
        return tg2_report(out, &acc, "CAME Atomo", 600u);
    }

    memset(&acc, 0, sizeof(acc));
    if (tg2_scan_came_twee(d, count, first_level, &acc)) {
        return tg2_report(out, &acc, "CAME TWEE", 500u);
    }

    memset(&acc, 0, sizeof(acc));
    if (tg2_scan_faac_slh(d, count, first_level, &acc)) {
        return tg2_report(out, &acc, "Faac SLH", 255u);
    }

    memset(&acc, 0, sizeof(acc));
    if (tg2_scan_alutech_at_4n(d, count, first_level, &acc)) {
        return tg2_report(out, &acc, "Alutech AT-4N", 400u);
    }

    return false;
}
