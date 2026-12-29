/* triada_proto_g3.c - Marantec / Marantec24 / Hormann HSM / Cham_Code.
 *
 * Pure-C11 ports of Momentum's lib/subghz/protocols decoders
 * (marantec.c, marantec24.c, hormann.c, chamberlain_code.c). Each decoder is
 * an edge-by-edge state machine fed with (level, duration_us) pairs; the
 * first protocol (in the order above) that emits at least one frame wins.
 */

#include "triada_proto_extra.h"

#include <string.h>

#define G3_DD(x, y) (((x) < (y)) ? ((y) - (x)) : ((x) - (y)))

typedef struct {
    bool have;
    const char* name;
    uint64_t key;
    uint8_t bits;
    uint16_t te;
    uint8_t repeats;
} g3_acc_t;

static uint64_t g3_mask(uint8_t bits) {
    return (bits >= 64u) ? ~(uint64_t)0 : (((uint64_t)1 << bits) - 1u);
}

static void g3_acc_add(g3_acc_t* a, const char* name, uint64_t key, uint8_t bits, uint16_t te) {
    key &= g3_mask(bits);
    if(!a->have) {
        a->have = true;
        a->name = name;
        a->key = key;
        a->bits = bits;
        a->te = te;
        a->repeats = 1;
        return;
    }
    if(strcmp(a->name, name) == 0 && a->bits == bits && a->key == key) {
        if(a->repeats < 255u) a->repeats++;
    }
}

static void g3_run(const uint16_t* d, size_t count, uint8_t fl,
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

/* Inline Manchester decoder (components/toolbox/manchester_decoder.c). */
#define G3_MAN_SHORT_LOW 0u
#define G3_MAN_SHORT_HIGH 2u
#define G3_MAN_LONG_LOW 4u
#define G3_MAN_LONG_HIGH 6u
#define G3_MAN_RESET 8u
#define G3_MAN_MID1 1u

static bool g3_man_advance(uint8_t* state, uint8_t event, bool* data) {
    static const uint8_t transitions[4] = {0x01u, 0x91u, 0x9Bu, 0xFBu};
    bool result = false;
    uint8_t new_state;
    if(event == G3_MAN_RESET) {
        new_state = G3_MAN_MID1;
    } else {
        new_state = (uint8_t)((transitions[*state] >> event) & 0x3u);
        if(new_state == *state) {
            new_state = G3_MAN_MID1;
        } else if(new_state == 2u) { /* Mid0 */
            if(data) *data = false;
            result = true;
        } else if(new_state == G3_MAN_MID1) {
            if(data) *data = true;
            result = true;
        }
    }
    *state = new_state;
    return result;
}

/* ------------------------------------------------------------------ */
/* Marantec (marantec.c)                                                */
/* ------------------------------------------------------------------ */

#define G3_MAR_TE_SHORT 1000u
#define G3_MAR_TE_LONG 2000u
#define G3_MAR_TE_DELTA 200u
#define G3_MAR_MIN_BITS 49u

typedef struct {
    uint32_t step;
    uint64_t data;
    uint8_t bits;
    uint8_t man_state;
    g3_acc_t* acc;
} g3_mar_t;

enum { G3_MAR_RESET = 0, G3_MAR_DATA = 1 };

static void g3_mar_feed(void* ctx, uint8_t level, uint32_t dur) {
    g3_mar_t* s = (g3_mar_t*)ctx;
    uint8_t event = G3_MAN_RESET;
    switch(s->step) {
    case G3_MAR_RESET:
        if(!level && G3_DD(dur, G3_MAR_TE_LONG * 5u) < G3_MAR_TE_DELTA * 8u) {
            s->step = G3_MAR_DATA;
            s->data = 1u;
            s->bits = 1u;
            (void)g3_man_advance(&s->man_state, G3_MAN_RESET, NULL);
        }
        break;
    case G3_MAR_DATA:
        if(!level) {
            if(G3_DD(dur, G3_MAR_TE_SHORT) < G3_MAR_TE_DELTA) {
                event = G3_MAN_SHORT_LOW;
            } else if(G3_DD(dur, G3_MAR_TE_LONG) < G3_MAR_TE_DELTA) {
                event = G3_MAN_LONG_LOW;
            } else if(dur >= (G3_MAR_TE_LONG * 2u + G3_MAR_TE_DELTA)) {
                if(s->bits == G3_MAR_MIN_BITS) {
                    g3_acc_add(s->acc, "Marantec", s->data, s->bits, (uint16_t)G3_MAR_TE_SHORT);
                }
                s->data = 1u;
                s->bits = 1u;
                (void)g3_man_advance(&s->man_state, G3_MAN_RESET, NULL);
            } else {
                s->step = G3_MAR_RESET;
            }
        } else {
            if(G3_DD(dur, G3_MAR_TE_SHORT) < G3_MAR_TE_DELTA) {
                event = G3_MAN_SHORT_HIGH;
            } else if(G3_DD(dur, G3_MAR_TE_LONG) < G3_MAR_TE_DELTA) {
                event = G3_MAN_LONG_HIGH;
            } else {
                s->step = G3_MAR_RESET;
            }
        }
        if(event != G3_MAN_RESET) {
            bool data = false;
            if(g3_man_advance(&s->man_state, event, &data)) {
                s->data = (s->data << 1) | (uint64_t)(data ? 1u : 0u);
                s->bits++;
            }
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Marantec24 (marantec24.c)                                            */
/* ------------------------------------------------------------------ */

#define G3_M24_TE_SHORT 800u
#define G3_M24_TE_LONG 1600u
#define G3_M24_TE_DELTA 200u
#define G3_M24_MIN_BITS 24u
#define G3_M24_GAP (G3_M24_TE_LONG * 9u)
#define G3_M24_GAP_TOL (G3_M24_TE_DELTA * 4u)

typedef struct {
    uint32_t step;
    uint32_t te_last;
    uint64_t data;
    uint8_t bits;
    g3_acc_t* acc;
} g3_m24_t;

enum { G3_M24_RESET = 0, G3_M24_SAVE = 1, G3_M24_CHECK = 2 };

static void g3_m24_feed(void* ctx, uint8_t level, uint32_t dur) {
    g3_m24_t* s = (g3_m24_t*)ctx;
    switch(s->step) {
    case G3_M24_RESET:
        if(!level && G3_DD(dur, G3_M24_GAP) < G3_M24_GAP_TOL) {
            s->data = 0;
            s->bits = 0;
            s->step = G3_M24_SAVE;
        }
        break;
    case G3_M24_SAVE:
        if(level) {
            s->te_last = dur;
            s->step = G3_M24_CHECK;
        } else {
            s->step = G3_M24_RESET;
        }
        break;
    case G3_M24_CHECK:
        if(!level) {
            if(G3_DD(s->te_last, G3_M24_TE_LONG) < G3_M24_TE_DELTA &&
               G3_DD(dur, G3_M24_TE_SHORT * 3u) < G3_M24_TE_DELTA) {
                s->data = (s->data << 1) | 0u;
                s->bits++;
                s->step = G3_M24_SAVE;
            } else if(G3_DD(s->te_last, G3_M24_TE_SHORT) < G3_M24_TE_DELTA &&
                      G3_DD(dur, G3_M24_TE_LONG * 2u) < G3_M24_TE_DELTA) {
                s->data = (s->data << 1) | 1u;
                s->bits++;
                s->step = G3_M24_SAVE;
            } else if(G3_DD(dur, G3_M24_GAP) < G3_M24_GAP_TOL) {
                if(G3_DD(s->te_last, G3_M24_TE_LONG) < G3_M24_TE_DELTA) {
                    s->data = (s->data << 1) | 0u;
                    s->bits++;
                }
                if(G3_DD(s->te_last, G3_M24_TE_SHORT) < G3_M24_TE_DELTA) {
                    s->data = (s->data << 1) | 1u;
                    s->bits++;
                }
                if(s->bits == G3_M24_MIN_BITS) {
                    g3_acc_add(s->acc, "Marantec24", s->data, s->bits, (uint16_t)G3_M24_TE_SHORT);
                }
                s->data = 0;
                s->bits = 0;
                s->step = G3_M24_RESET;
            } else {
                s->step = G3_M24_RESET;
            }
        } else {
            s->step = G3_M24_RESET;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Hormann HSM (hormann.c)                                              */
/* ------------------------------------------------------------------ */

#define G3_HOR_TE_SHORT 500u
#define G3_HOR_TE_LONG 1000u
#define G3_HOR_TE_DELTA 200u
#define G3_HOR_MIN_BITS 44u
#define G3_HOR_PATTERN 0xFF000000003ULL

typedef struct {
    uint32_t step;
    uint32_t te_last;
    uint64_t data;
    uint8_t bits;
    g3_acc_t* acc;
} g3_hor_t;

enum { G3_HOR_RESET = 0, G3_HOR_STARTBIT = 1, G3_HOR_SAVE = 2, G3_HOR_CHECK = 3 };

static void g3_hor_feed(void* ctx, uint8_t level, uint32_t dur) {
    g3_hor_t* s = (g3_hor_t*)ctx;
    switch(s->step) {
    case G3_HOR_RESET:
        if(level && G3_DD(dur, G3_HOR_TE_SHORT * 24u) < G3_HOR_TE_DELTA * 24u) {
            s->step = G3_HOR_STARTBIT;
        }
        break;
    case G3_HOR_STARTBIT:
        if(!level && G3_DD(dur, G3_HOR_TE_SHORT) < G3_HOR_TE_DELTA) {
            s->step = G3_HOR_SAVE;
            s->data = 0;
            s->bits = 0;
        } else {
            s->step = G3_HOR_RESET;
        }
        break;
    case G3_HOR_SAVE:
        if(level) {
            if(dur >= (G3_HOR_TE_SHORT * 5u) && (s->data & G3_HOR_PATTERN) == G3_HOR_PATTERN) {
                s->step = G3_HOR_STARTBIT;
                if(s->bits >= G3_HOR_MIN_BITS) {
                    g3_acc_add(s->acc, "Hormann HSM", s->data, s->bits, (uint16_t)G3_HOR_TE_SHORT);
                }
                break;
            }
            s->te_last = dur;
            s->step = G3_HOR_CHECK;
        } else {
            s->step = G3_HOR_RESET;
        }
        break;
    case G3_HOR_CHECK:
        if(!level) {
            if(G3_DD(s->te_last, G3_HOR_TE_SHORT) < G3_HOR_TE_DELTA &&
               G3_DD(dur, G3_HOR_TE_LONG) < G3_HOR_TE_DELTA) {
                s->data = (s->data << 1) | 0u;
                s->bits++;
                s->step = G3_HOR_SAVE;
            } else if(G3_DD(s->te_last, G3_HOR_TE_LONG) < G3_HOR_TE_DELTA &&
                      G3_DD(dur, G3_HOR_TE_SHORT) < G3_HOR_TE_DELTA) {
                s->data = (s->data << 1) | 1u;
                s->bits++;
                s->step = G3_HOR_SAVE;
            } else {
                s->step = G3_HOR_RESET;
            }
        } else {
            s->step = G3_HOR_RESET;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Chamberlain code / Cham_Code (chamberlain_code.c)                    */
/* ------------------------------------------------------------------ */

#define G3_CH_SHORT 1000u
#define G3_CH_DELTA 200u
#define G3_CH_MIN_BITS 10u

#define G3_CH_SYM_STOP 0x1u
#define G3_CH_SYM_1 0x3u
#define G3_CH_SYM_0 0x7u

#define G3_CH_7_MASK 0xF000000FF0FULL
#define G3_CH_7_CHECK 0x10000001101ULL
#define G3_CH_8_MASK 0xF00000F00FULL
#define G3_CH_8_CHECK 0x1000001001ULL
#define G3_CH_9_MASK 0xF000000000FULL
#define G3_CH_9_CHECK 0x10000000001ULL

typedef struct {
    uint32_t step;
    uint32_t te_last;
    uint64_t data;
    uint8_t bits;
    g3_acc_t* acc;
} g3_ch_t;

enum { G3_CH_RESET = 0, G3_CH_STARTBIT = 1, G3_CH_SAVE = 2, G3_CH_CHECK = 3 };

static bool g3_ch_parse(uint64_t* data, uint8_t* bits) {
    uint64_t d = *data;
    uint8_t b = *bits;
    if(b > G3_CH_MIN_BITS + 1u) return false;
    if((d & G3_CH_7_MASK) == G3_CH_7_CHECK) {
        b = 7;
        d &= ~G3_CH_7_MASK;
        d = (d >> 12) | ((d >> 4) & 0xFULL);
    } else if((d & G3_CH_8_MASK) == G3_CH_8_CHECK) {
        b = 8;
        d &= ~G3_CH_8_MASK;
        d = (d >> 4) | (G3_CH_SYM_0 << 8);
    } else if((d & G3_CH_9_MASK) == G3_CH_9_CHECK) {
        b = 9;
        d &= ~G3_CH_9_MASK;
        d >>= 4;
    } else {
        return false;
    }
    /* to_bit(): nibble i (LSB first) -> data bit i */
    uint64_t tmp = d;
    uint64_t res = 0;
    for(uint8_t i = 0; i < b; i++) {
        const uint64_t nib = tmp & 0xFULL;
        if(nib == G3_CH_SYM_0) {
            /* bit stays 0 */
        } else if(nib == G3_CH_SYM_1) {
            res |= ((uint64_t)1 << i);
        } else {
            return false;
        }
        tmp >>= 4;
    }
    *data = res;
    *bits = b;
    return true;
}

static void g3_ch_feed(void* ctx, uint8_t level, uint32_t dur) {
    g3_ch_t* s = (g3_ch_t*)ctx;
    switch(s->step) {
    case G3_CH_RESET:
        if(!level && G3_DD(dur, G3_CH_SHORT * 39u) < G3_CH_DELTA * 20u) {
            s->step = G3_CH_STARTBIT;
        }
        break;
    case G3_CH_STARTBIT:
        if(level && G3_DD(dur, G3_CH_SHORT) < G3_CH_DELTA) {
            s->data = (((uint64_t)0 << 4) | G3_CH_SYM_STOP);
            s->bits = 1;
            s->step = G3_CH_SAVE;
        } else {
            s->step = G3_CH_RESET;
        }
        break;
    case G3_CH_SAVE:
        if(!level) {
            if(dur > G3_CH_SHORT * 5u) {
                if(s->bits >= G3_CH_MIN_BITS) {
                    uint64_t key = s->data;
                    uint8_t nb = s->bits;
                    if(g3_ch_parse(&key, &nb)) {
                        g3_acc_add(s->acc, "Cham_Code", key, nb, (uint16_t)G3_CH_SHORT);
                    }
                }
                s->step = G3_CH_RESET;
            } else {
                s->te_last = dur;
                s->step = G3_CH_CHECK;
            }
        } else {
            s->step = G3_CH_RESET;
        }
        break;
    case G3_CH_CHECK:
        if(level) {
            if(G3_DD(s->te_last, G3_CH_SHORT * 3u) < G3_CH_DELTA &&
               G3_DD(dur, G3_CH_SHORT) < G3_CH_DELTA) {
                s->data = (s->data << 4) | G3_CH_SYM_STOP;
                s->bits++;
                s->step = G3_CH_SAVE;
            } else if(G3_DD(s->te_last, G3_CH_SHORT * 2u) < G3_CH_DELTA &&
                      G3_DD(dur, G3_CH_SHORT * 2u) < G3_CH_DELTA) {
                s->data = (s->data << 4) | G3_CH_SYM_1;
                s->bits++;
                s->step = G3_CH_SAVE;
            } else if(G3_DD(s->te_last, G3_CH_SHORT) < G3_CH_DELTA &&
                      G3_DD(dur, G3_CH_SHORT * 3u) < G3_CH_DELTA) {
                s->data = (s->data << 4) | G3_CH_SYM_0;
                s->bits++;
                s->step = G3_CH_SAVE;
            } else {
                s->step = G3_CH_RESET;
            }
        } else {
            s->step = G3_CH_RESET;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Group entry                                                          */
/* ------------------------------------------------------------------ */

static void g3_fill(g3_acc_t* acc, triada_proto_extra_t* out) {
    out->valid = true;
    strncpy(out->protocol, acc->name, sizeof(out->protocol) - 1u);
    out->protocol[sizeof(out->protocol) - 1u] = '\0';
    out->key = acc->key;
    out->bit_count = acc->bits;
    out->te_us = acc->te;
    out->repeats = acc->repeats ? acc->repeats : 1u;
    out->sync_ratio = 0;
}

bool triada_proto_g3_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                             triada_proto_extra_t* out) {
    if(out == NULL) return false;
    memset(out, 0, sizeof(*out));
    if(d == NULL || count == 0u) return false;

    g3_acc_t acc;

    {
        g3_mar_t st;
        memset(&st, 0, sizeof(st));
        memset(&acc, 0, sizeof(acc));
        st.man_state = G3_MAN_MID1;
        st.acc = &acc;
        g3_run(d, count, first_level, g3_mar_feed, &st);
        if(acc.have) {
            g3_fill(&acc, out);
            return true;
        }
    }
    {
        g3_m24_t st;
        memset(&st, 0, sizeof(st));
        memset(&acc, 0, sizeof(acc));
        st.acc = &acc;
        g3_run(d, count, first_level, g3_m24_feed, &st);
        if(acc.have) {
            g3_fill(&acc, out);
            return true;
        }
    }
    {
        g3_hor_t st;
        memset(&st, 0, sizeof(st));
        memset(&acc, 0, sizeof(acc));
        st.acc = &acc;
        g3_run(d, count, first_level, g3_hor_feed, &st);
        if(acc.have) {
            g3_fill(&acc, out);
            return true;
        }
    }
    {
        g3_ch_t st;
        memset(&st, 0, sizeof(st));
        memset(&acc, 0, sizeof(acc));
        st.acc = &acc;
        g3_run(d, count, first_level, g3_ch_feed, &st);
        if(acc.have) {
            g3_fill(&acc, out);
            return true;
        }
    }
    return false;
}
