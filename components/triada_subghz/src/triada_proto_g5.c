/* triada_proto_g5.c - Hay21 / X10 / GangQi / Beninca ARC.
 *
 * Pure-C11 ports of Momentum's lib/subghz/protocols decoders
 * (hay21.c, x10.c, gangqi.c, beninca_arc.c). Each decoder is an edge-by-edge
 * state machine fed with (level, duration_us) pairs; the first protocol (in
 * the order above) that emits at least one frame wins.
 *
 *   Hay21        TE 300 us, long 700 us, delta 150, 21 bits. Gap-delimited:
 *                LOW gap 6*long (4200 +- 3*delta) arms the decoder, then
 *                1 = HIGH long + LOW short, 0 = HIGH short + LOW long; the
 *                last bit rides the inter-frame gap (4200 +- 2*delta), which
 *                closes the frame. Frames chain so every other frame decodes
 *                (the gap that ends one frame arms the next).
 *   X10          TE 600 us, long 1800 us, delta 100, 32 bits. Header HIGH
 *                16*TE (+-7*delta) + LOW 8*TE (+-5*delta), then 1 = HIGH TE
 *                + LOW long (+-2*delta), 0 = HIGH TE + LOW TE. The first
 *                HIGH TE after the 32nd bit finalizes the frame when both
 *                complement bytes check out (b3^b2 == 0xFF, b1^b0 == 0xFF).
 *   GangQi       TE 500 us, long 1200 us, delta 200, 34 bits. Gap-delimited:
 *                LOW gap 2*long (2400 +- 3*delta) arms the decoder, then
 *                0 = HIGH short + LOW long, 1 = HIGH long + LOW short; the
 *                last bit rides the inter-frame gap (the encoder emits
 *                4*short + delta = 2200 us, inside the window). Frames chain
 *                so every other frame decodes (gap re-arm).
 *   Beninca ARC  TE 300 us, long 600 us, delta 155, 128 bits sent as two
 *                64-bit halves. LOW gap 16*long (9600 +- 15*delta) arms the
 *                decoder; 1 = HIGH short + LOW long, 0 = HIGH long + LOW
 *                short. On the HIGH after bit 64 the first half is latched
 *                (generic.data); the HIGH after bit 128 (the encoder's stop
 *                bit) latches the second half (generic.data_2) and completes
 *                the frame. key reports the first (Key) half; repeats must
 *                match both halves.
 *
 * A decoded frame is what the reference decoder callback would receive:
 * decode_data (MSB-first) and decode_count_bit. The whole capture is scanned
 * and identical repeated frames are counted (up to 255). sync_ratio carries
 * the header width in TE units for protocols with an in-frame header (X10
 * preamble HIGH 16*TE) and 0 for the gap-delimited ones.
 *
 * Duration lists follow the component convention: element i has level
 * first_level XOR (i & 1), 1 = carrier on (HIGH). Durations are microseconds
 * and saturate at 65535. */

#include "triada_proto_extra.h"

#include <string.h>

#define G5_DD(x, y) (((x) < (y)) ? ((y) - (x)) : ((x) - (y)))

typedef struct {
    bool have;
    const char* name;
    uint64_t key;
    uint64_t key2; /* Beninca ARC: second (Data) half must match too */
    bool use2;
    uint8_t bits;
    uint16_t te;
    uint8_t repeats;
} g5_acc_t;

static uint64_t g5_mask(uint8_t bits) {
    return (bits >= 64u) ? ~(uint64_t)0 : (((uint64_t)1 << bits) - 1u);
}

static void g5_acc_add(
    g5_acc_t* a, const char* name, uint64_t key, uint64_t key2, bool use2, uint8_t bits,
    uint16_t te) {
    if(!a->have) {
        a->have = true;
        a->name = name;
        a->key = key;
        a->key2 = key2;
        a->use2 = use2;
        a->bits = bits;
        a->te = te;
        a->repeats = 1;
        return;
    }
    if(strcmp(a->name, name) == 0 && a->bits == bits && a->key == key &&
       (!a->use2 || a->key2 == key2)) {
        if(a->repeats < 255u) a->repeats++;
    }
}

static void g5_run(const uint16_t* d, size_t count, uint8_t fl,
                   void (*feed)(void* st, uint8_t level, uint32_t dur), void* st) {
    for(size_t i = 0; i < count; i++) {
        const uint8_t level = (uint8_t)((fl ^ (uint8_t)(i & 1u)) & 1u);
        feed(st, level, (uint32_t)d[i]);
    }
    /* If the next expected level is LOW the capture ended on a HIGH pulse;
     * append a synthetic idle gap so gap-terminated frames can finalize. */
    if(((fl ^ (uint8_t)(count & 1u)) & 1u) == 0u) {
        feed(st, 0u, 60000u);
    }
}

/* ------------------------------------------------------------------ */
/* Hay21 (hay21.c)                                                      */
/* ------------------------------------------------------------------ */

#define G5_HAY_TE_SHORT 300u
#define G5_HAY_TE_LONG 700u
#define G5_HAY_TE_DELTA 150u
#define G5_HAY_MIN_BITS 21u
#define G5_HAY_NAME "Hay21"

typedef struct {
    uint32_t step;
    uint32_t te_last;
    uint64_t data;
    uint8_t bits;
    g5_acc_t* acc;
} g5_hay_t;

enum { G5_HAY_RESET = 0, G5_HAY_SAVE = 1, G5_HAY_CHECK = 2 };

static void g5_hay_feed(void* ctx, uint8_t level, uint32_t dur) {
    g5_hay_t* s = (g5_hay_t*)ctx;
    switch(s->step) {
    case G5_HAY_RESET:
        if(!level && G5_DD(dur, G5_HAY_TE_LONG * 6u) < G5_HAY_TE_DELTA * 3u) {
            /* Found GAP */
            s->data = 0;
            s->bits = 0;
            s->step = G5_HAY_SAVE;
        }
        break;
    case G5_HAY_SAVE:
        if(level) {
            s->te_last = dur;
            s->step = G5_HAY_CHECK;
        } else {
            s->step = G5_HAY_RESET;
        }
        break;
    case G5_HAY_CHECK:
        if(!level) {
            /* Bit 1 is long + short timing */
            if(G5_DD(s->te_last, G5_HAY_TE_LONG) < G5_HAY_TE_DELTA &&
               G5_DD(dur, G5_HAY_TE_SHORT) < G5_HAY_TE_DELTA) {
                s->data = (s->data << 1) | 1u;
                s->bits++;
                s->step = G5_HAY_SAVE;
                /* Bit 0 is short + long timing */
            } else if(
                G5_DD(s->te_last, G5_HAY_TE_SHORT) < G5_HAY_TE_DELTA &&
                G5_DD(dur, G5_HAY_TE_LONG) < G5_HAY_TE_DELTA) {
                s->data = (s->data << 1) | 0u;
                s->bits++;
                s->step = G5_HAY_SAVE;
            } else if(
                /* End of the key */
                G5_DD(dur, G5_HAY_TE_LONG * 6u) < G5_HAY_TE_DELTA * 2u) {
                /* Found next GAP and add bit 0 or 1 */
                if(G5_DD(s->te_last, G5_HAY_TE_LONG) < G5_HAY_TE_DELTA) {
                    s->data = (s->data << 1) | 1u;
                    s->bits++;
                }
                if(G5_DD(s->te_last, G5_HAY_TE_SHORT) < G5_HAY_TE_DELTA) {
                    s->data = (s->data << 1) | 0u;
                    s->bits++;
                }
                /* If got 21 bits key reading is finished */
                if(s->bits == G5_HAY_MIN_BITS) {
                    g5_acc_add(s->acc, G5_HAY_NAME, s->data, 0u, false, s->bits,
                               (uint16_t)G5_HAY_TE_SHORT);
                }
                s->data = 0;
                s->bits = 0;
                s->step = G5_HAY_RESET;
            } else {
                s->step = G5_HAY_RESET;
            }
        } else {
            s->step = G5_HAY_RESET;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* X10 (x10.c)                                                          */
/* ------------------------------------------------------------------ */

#define G5_X10_TE_SHORT 600u
#define G5_X10_TE_LONG 1800u
#define G5_X10_TE_DELTA 100u
#define G5_X10_MIN_BITS 32u
#define G5_X10_NAME "X10"
#define G5_X10_SYNC_RATIO 16u /* header HIGH pulse = 16*TE */

typedef struct {
    uint32_t step;
    uint32_t te_last;
    uint64_t data;
    uint8_t bits;
    g5_acc_t* acc;
} g5_x10_t;

enum { G5_X10_RESET = 0, G5_X10_PREAMBLE = 1, G5_X10_SAVE = 2, G5_X10_CHECK = 3 };

/* subghz_protocol_x10_validate(): bytes 2 and 3, bytes 1 and 0 complement. */
static bool g5_x10_validate(uint64_t data, uint8_t bits) {
    return bits >= G5_X10_MIN_BITS &&
           ((((data >> 24) ^ (data >> 16)) & 0xFF) == 0xFF) &&
           ((((data >> 8) ^ data) & 0xFF) == 0xFF);
}

static void g5_x10_reset(g5_x10_t* s) {
    s->data = 0;
    s->bits = 0;
    s->step = G5_X10_RESET;
}

static void g5_x10_feed(void* ctx, uint8_t level, uint32_t dur) {
    g5_x10_t* s = (g5_x10_t*)ctx;
    switch(s->step) {
    case G5_X10_RESET:
        if(level && G5_DD(dur, G5_X10_TE_SHORT * 16u) < G5_X10_TE_DELTA * 7u) {
            s->step = G5_X10_PREAMBLE;
        }
        break;
    case G5_X10_PREAMBLE:
        if(!level && G5_DD(dur, G5_X10_TE_SHORT * 8u) < G5_X10_TE_DELTA * 5u) {
            s->step = G5_X10_SAVE;
            s->data = 0;
            s->bits = 0;
        } else {
            g5_x10_reset(s);
        }
        break;
    case G5_X10_SAVE:
        if(level) {
            if(G5_DD(dur, G5_X10_TE_SHORT) < G5_X10_TE_DELTA) {
                if(s->bits == G5_X10_MIN_BITS) {
                    s->step = G5_X10_RESET;
                    if(g5_x10_validate(s->data, s->bits)) {
                        g5_acc_add(s->acc, G5_X10_NAME, s->data, 0u, false, s->bits,
                                   (uint16_t)G5_X10_TE_SHORT);
                    }
                    g5_x10_reset(s);
                } else {
                    s->te_last = dur;
                    s->step = G5_X10_CHECK;
                }
            } else {
                g5_x10_reset(s);
            }
        } else {
            g5_x10_reset(s);
        }
        break;
    case G5_X10_CHECK:
        if(!level) {
            if(G5_DD(s->te_last, G5_X10_TE_SHORT) < G5_X10_TE_DELTA &&
               G5_DD(dur, G5_X10_TE_SHORT) < G5_X10_TE_DELTA) {
                s->data = (s->data << 1) | 0u;
                s->bits++;
                s->step = G5_X10_SAVE;
            } else if(
                G5_DD(s->te_last, G5_X10_TE_SHORT) < G5_X10_TE_DELTA &&
                G5_DD(dur, G5_X10_TE_LONG) < G5_X10_TE_DELTA * 2u) {
                s->data = (s->data << 1) | 1u;
                s->bits++;
                s->step = G5_X10_SAVE;
            } else {
                g5_x10_reset(s);
            }
        } else {
            g5_x10_reset(s);
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* GangQi (gangqi.c)                                                    */
/* ------------------------------------------------------------------ */

#define G5_GQ_TE_SHORT 500u
#define G5_GQ_TE_LONG 1200u
#define G5_GQ_TE_DELTA 200u
#define G5_GQ_MIN_BITS 34u
#define G5_GQ_NAME "GangQi"

typedef struct {
    uint32_t step;
    uint32_t te_last;
    uint64_t data;
    uint8_t bits;
    g5_acc_t* acc;
} g5_gq_t;

enum { G5_GQ_RESET = 0, G5_GQ_SAVE = 1, G5_GQ_CHECK = 2 };

static void g5_gq_feed(void* ctx, uint8_t level, uint32_t dur) {
    g5_gq_t* s = (g5_gq_t*)ctx;
    switch(s->step) {
    case G5_GQ_RESET:
        if(!level && G5_DD(dur, G5_GQ_TE_LONG * 2u) < G5_GQ_TE_DELTA * 3u) {
            /* Found GAP */
            s->data = 0;
            s->bits = 0;
            s->step = G5_GQ_SAVE;
        }
        break;
    case G5_GQ_SAVE:
        if(level) {
            s->te_last = dur;
            s->step = G5_GQ_CHECK;
        } else {
            s->step = G5_GQ_RESET;
        }
        break;
    case G5_GQ_CHECK:
        if(!level) {
            /* Bit 0 is short and long timing */
            if(G5_DD(s->te_last, G5_GQ_TE_SHORT) < G5_GQ_TE_DELTA &&
               G5_DD(dur, G5_GQ_TE_LONG) < G5_GQ_TE_DELTA) {
                s->data = (s->data << 1) | 0u;
                s->bits++;
                s->step = G5_GQ_SAVE;
                /* Bit 1 is long and short timing */
            } else if(
                G5_DD(s->te_last, G5_GQ_TE_LONG) < G5_GQ_TE_DELTA &&
                G5_DD(dur, G5_GQ_TE_SHORT) < G5_GQ_TE_DELTA) {
                s->data = (s->data << 1) | 1u;
                s->bits++;
                s->step = G5_GQ_SAVE;
            } else if(
                /* End of the key */
                G5_DD(dur, G5_GQ_TE_LONG * 2u) < G5_GQ_TE_DELTA * 3u) {
                /* Found next GAP and add bit 0 or 1 (only bit 0 was found
                 * on the remotes) */
                if(G5_DD(s->te_last, G5_GQ_TE_SHORT) < G5_GQ_TE_DELTA) {
                    s->data = (s->data << 1) | 0u;
                    s->bits++;
                }
                if(G5_DD(s->te_last, G5_GQ_TE_LONG) < G5_GQ_TE_DELTA) {
                    s->data = (s->data << 1) | 1u;
                    s->bits++;
                }
                /* If got 34 bits key reading is finished */
                if(s->bits == G5_GQ_MIN_BITS) {
                    g5_acc_add(s->acc, G5_GQ_NAME, s->data, 0u, false, s->bits,
                               (uint16_t)G5_GQ_TE_SHORT);
                }
                s->data = 0;
                s->bits = 0;
                s->step = G5_GQ_RESET;
            } else {
                s->step = G5_GQ_RESET;
            }
        } else {
            s->step = G5_GQ_RESET;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Beninca ARC (beninca_arc.c)                                          */
/* ------------------------------------------------------------------ */

#define G5_BEN_TE_SHORT 300u
#define G5_BEN_TE_LONG 600u
#define G5_BEN_TE_DELTA 155u
#define G5_BEN_MIN_BITS 128u
#define G5_BEN_NAME "Beninca ARC"

typedef struct {
    uint32_t step;
    uint32_t te_last;
    uint64_t decode_data;
    uint8_t decode_count_bit;
    uint64_t data;   /* generic.data: first 64-bit half */
    uint64_t data_2; /* generic.data_2: second 64-bit half */
    g5_acc_t* acc;
} g5_ben_t;

enum { G5_BEN_START = 0, G5_BEN_HIGH = 1, G5_BEN_LOW = 2 };

static void g5_ben_feed(void* ctx, uint8_t level, uint32_t dur) {
    g5_ben_t* s = (g5_ben_t*)ctx;
    switch(s->step) {
    case G5_BEN_START:
        if(!level && G5_DD(dur, G5_BEN_TE_LONG * 16u) < G5_BEN_TE_DELTA * 15u) {
            /* GAP (9300 +- 2325 us) found switch to next state */
            s->decode_data = 0;
            s->decode_count_bit = 0;
            s->step = G5_BEN_HIGH;
        }
        /* No GAP so stay in current state */
        break;
    case G5_BEN_HIGH:
        if(level) {
            s->te_last = dur;
            s->step = G5_BEN_LOW;
            /* Check if we have collected enough bits */
            if(s->decode_count_bit == (G5_BEN_MIN_BITS / 2u) && s->decode_data != 0u) {
                /* Half data captured 64 bits */
                s->data = s->decode_data;
                s->decode_data = 0;
            } else if(s->decode_count_bit == G5_BEN_MIN_BITS) {
                /* Full data captured 128 bits */
                s->data_2 = s->decode_data;
                s->step = G5_BEN_START;
                g5_acc_add(s->acc, G5_BEN_NAME, s->data, s->data_2, true, G5_BEN_MIN_BITS,
                           (uint16_t)G5_BEN_TE_SHORT);
                break;
            }
        } else {
            s->step = G5_BEN_START;
        }
        break;
    case G5_BEN_LOW:
        if(!level) {
            /* Bit 1 is short and long timing = 300us HIGH (te_last) and
             * 600us LOW */
            if(G5_DD(s->te_last, G5_BEN_TE_SHORT) < G5_BEN_TE_DELTA &&
               G5_DD(dur, G5_BEN_TE_LONG) < G5_BEN_TE_DELTA) {
                s->decode_data = (s->decode_data << 1) | 1u;
                s->decode_count_bit++;
                s->step = G5_BEN_HIGH;
                /* Bit 0 is long and short timing = 600us HIGH (te_last) and
                 * 300us LOW */
            } else if(
                G5_DD(s->te_last, G5_BEN_TE_LONG) < G5_BEN_TE_DELTA &&
                G5_DD(dur, G5_BEN_TE_SHORT) < G5_BEN_TE_DELTA) {
                s->decode_data = (s->decode_data << 1) | 0u;
                s->decode_count_bit++;
                s->step = G5_BEN_HIGH;
            } else {
                s->step = G5_BEN_START;
            }
        } else {
            s->step = G5_BEN_START;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Group entry                                                          */
/* ------------------------------------------------------------------ */

static void g5_fill(g5_acc_t* acc, triada_proto_extra_t* out, uint8_t sync_ratio) {
    out->valid = true;
    strncpy(out->protocol, acc->name, sizeof(out->protocol) - 1u);
    out->protocol[sizeof(out->protocol) - 1u] = '\0';
    out->key = acc->key & g5_mask(acc->bits);
    out->bit_count = acc->bits;
    out->te_us = acc->te;
    out->repeats = acc->repeats ? acc->repeats : 1u;
    out->sync_ratio = sync_ratio;
}

bool triada_proto_g5_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                             triada_proto_extra_t* out) {
    if(out == NULL) return false;
    memset(out, 0, sizeof(*out));
    if(d == NULL || count == 0u) return false;

    g5_acc_t acc;

    {
        g5_hay_t st;
        memset(&st, 0, sizeof(st));
        memset(&acc, 0, sizeof(acc));
        st.acc = &acc;
        g5_run(d, count, first_level, g5_hay_feed, &st);
        if(acc.have) {
            g5_fill(&acc, out, 0u);
            return true;
        }
    }
    {
        g5_x10_t st;
        memset(&st, 0, sizeof(st));
        memset(&acc, 0, sizeof(acc));
        st.acc = &acc;
        g5_run(d, count, first_level, g5_x10_feed, &st);
        if(acc.have) {
            g5_fill(&acc, out, G5_X10_SYNC_RATIO);
            return true;
        }
    }
    {
        g5_gq_t st;
        memset(&st, 0, sizeof(st));
        memset(&acc, 0, sizeof(acc));
        st.acc = &acc;
        g5_run(d, count, first_level, g5_gq_feed, &st);
        if(acc.have) {
            g5_fill(&acc, out, 0u);
            return true;
        }
    }
    {
        g5_ben_t st;
        memset(&st, 0, sizeof(st));
        memset(&acc, 0, sizeof(acc));
        st.acc = &acc;
        g5_run(d, count, first_level, g5_ben_feed, &st);
        if(acc.have) {
            g5_fill(&acc, out, 0u);
            return true;
        }
    }
    return false;
}
