/* triada_proto_g1.c - Holtek / Holtek_HT12X / MegaCode / Mastercode.
 *
 * Faithful pure-C11 ports of Momentum's lib/subghz/protocols decoders
 * (holtek.c, holtek_ht12x.c, megacode.c, mastercode.c). Each decoder is an
 * edge-by-edge state machine fed with (level, duration_us) pairs; the
 * first protocol (in the order above) that emits at least one frame wins.
 */

#include "triada_proto_extra.h"

#include <string.h>

#define G1_DD(x, y) (((x) < (y)) ? ((y) - (x)) : ((x) - (y)))

typedef struct {
    bool have;
    const char* name;
    uint64_t key;
    uint8_t bits;
    uint16_t te;
    uint8_t repeats;
} g1_acc_t;

static uint64_t g1_mask(uint8_t bits) {
    return (bits >= 64u) ? ~(uint64_t)0 : (((uint64_t)1 << bits) - 1u);
}

static void g1_acc_add(g1_acc_t* a, const char* name, uint64_t key, uint8_t bits, uint16_t te) {
    key &= g1_mask(bits);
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

/* Feed a whole capture (plus one synthetic trailing idle LOW gap when the
 * capture ends on a HIGH pulse) into an edge callback. */
static void g1_run(const uint16_t* d, size_t count, uint8_t fl, g1_acc_t* acc,
                   void (*feed)(void* st, uint8_t level, uint32_t dur), void* st) {
    for(size_t i = 0; i < count; i++) {
        const uint8_t level = (uint8_t)((fl ^ (uint8_t)(i & 1u)) & 1u);
        feed(st, level, (uint32_t)d[i]);
    }
    /* next expected level: if LOW, the line is idle after the capture */
    if(((fl ^ (uint8_t)(count & 1u)) & 1u) == 0u) {
        feed(st, 0u, 60000u);
    }
    (void)acc;
}

/* ------------------------------------------------------------------ */
/* Holtek (holtek.c)                                                    */
/* ------------------------------------------------------------------ */

#define G1_HOLTEK_TE_SHORT 430u
#define G1_HOLTEK_TE_LONG 870u
#define G1_HOLTEK_TE_DELTA 100u
#define G1_HOLTEK_MIN_BITS 40u
#define G1_HOLTEK_HEADER_MASK 0xF000000000ULL
#define G1_HOLTEK_HEADER 0x5000000000ULL

typedef struct {
    uint32_t step;
    uint32_t te_last;
    uint64_t data;
    uint8_t bits;
    g1_acc_t* acc;
} g1_holtek_t;

enum { G1_HOLTEK_RESET = 0, G1_HOLTEK_START, G1_HOLTEK_SAVE, G1_HOLTEK_CHECK };

static void g1_holtek_feed(void* ctx, uint8_t level, uint32_t dur) {
    g1_holtek_t* s = (g1_holtek_t*)ctx;
    switch(s->step) {
    case G1_HOLTEK_RESET:
        if(!level && G1_DD(dur, G1_HOLTEK_TE_SHORT * 36u) < G1_HOLTEK_TE_DELTA * 36u) {
            s->step = G1_HOLTEK_START;
        }
        break;
    case G1_HOLTEK_START:
        if(level && G1_DD(dur, G1_HOLTEK_TE_SHORT) < G1_HOLTEK_TE_DELTA) {
            s->step = G1_HOLTEK_SAVE;
            s->data = 0;
            s->bits = 0;
        } else {
            s->step = G1_HOLTEK_RESET;
        }
        break;
    case G1_HOLTEK_SAVE:
        if(!level) {
            if(dur >= G1_HOLTEK_TE_SHORT * 10u + G1_HOLTEK_TE_DELTA) {
                if(s->bits == G1_HOLTEK_MIN_BITS &&
                   (s->data & G1_HOLTEK_HEADER_MASK) == G1_HOLTEK_HEADER) {
                    g1_acc_add(s->acc, "Holtek", s->data, s->bits, (uint16_t)G1_HOLTEK_TE_SHORT);
                }
                s->data = 0;
                s->bits = 0;
                s->step = G1_HOLTEK_START;
                break;
            }
            s->te_last = dur;
            s->step = G1_HOLTEK_CHECK;
        } else {
            s->step = G1_HOLTEK_RESET;
        }
        break;
    case G1_HOLTEK_CHECK:
        if(level) {
            if(G1_DD(s->te_last, G1_HOLTEK_TE_SHORT) < G1_HOLTEK_TE_DELTA &&
               G1_DD(dur, G1_HOLTEK_TE_LONG) < G1_HOLTEK_TE_DELTA * 2u) {
                s->data = (s->data << 1) | 0u;
                s->bits++;
                s->step = G1_HOLTEK_SAVE;
            } else if(G1_DD(s->te_last, G1_HOLTEK_TE_LONG) < G1_HOLTEK_TE_DELTA * 2u &&
                      G1_DD(dur, G1_HOLTEK_TE_SHORT) < G1_HOLTEK_TE_DELTA) {
                s->data = (s->data << 1) | 1u;
                s->bits++;
                s->step = G1_HOLTEK_SAVE;
            } else {
                s->step = G1_HOLTEK_RESET;
            }
        } else {
            s->step = G1_HOLTEK_RESET;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Holtek_HT12X (holtek_ht12x.c)                                        */
/* ------------------------------------------------------------------ */

#define G1_HT12X_TE_SHORT 320u
#define G1_HT12X_TE_LONG 640u
#define G1_HT12X_TE_DELTA 200u
#define G1_HT12X_MIN_BITS 12u

typedef struct {
    uint32_t step;
    uint32_t te_last;
    uint64_t data;
    uint8_t bits;
    uint32_t te_sum;
    uint64_t last_data;
    g1_acc_t* acc;
} g1_ht12x_t;

enum { G1_HT12X_RESET = 0, G1_HT12X_START, G1_HT12X_SAVE, G1_HT12X_CHECK };

static void g1_ht12x_feed(void* ctx, uint8_t level, uint32_t dur) {
    g1_ht12x_t* s = (g1_ht12x_t*)ctx;
    switch(s->step) {
    case G1_HT12X_RESET:
        if(!level && G1_DD(dur, G1_HT12X_TE_SHORT * 28u) < G1_HT12X_TE_DELTA * 20u) {
            s->step = G1_HT12X_START;
        }
        break;
    case G1_HT12X_START:
        if(level && G1_DD(dur, G1_HT12X_TE_SHORT) < G1_HT12X_TE_DELTA) {
            s->step = G1_HT12X_SAVE;
            s->data = 0;
            s->bits = 0;
            s->te_sum = dur;
        } else {
            s->step = G1_HT12X_RESET;
        }
        break;
    case G1_HT12X_SAVE:
        if(!level) {
            if(dur >= G1_HT12X_TE_SHORT * 10u + G1_HT12X_TE_DELTA) {
                if(s->bits == G1_HT12X_MIN_BITS) {
                    if(s->last_data == s->data && s->last_data != 0u) {
                        uint32_t te = s->te_sum / ((uint32_t)s->bits * 3u + 1u);
                        if(te == 0u) te = G1_HT12X_TE_SHORT;
                        g1_acc_add(s->acc, "Holtek_HT12X", s->data, s->bits, (uint16_t)te);
                    }
                    s->last_data = s->data;
                }
                s->data = 0;
                s->bits = 0;
                s->te_sum = 0;
                s->step = G1_HT12X_START;
                break;
            }
            s->te_last = dur;
            s->te_sum += dur;
            s->step = G1_HT12X_CHECK;
        } else {
            s->step = G1_HT12X_RESET;
        }
        break;
    case G1_HT12X_CHECK:
        if(level) {
            s->te_sum += dur;
            if(G1_DD(s->te_last, G1_HT12X_TE_LONG) < G1_HT12X_TE_DELTA * 2u &&
               G1_DD(dur, G1_HT12X_TE_SHORT) < G1_HT12X_TE_DELTA) {
                s->data = (s->data << 1) | 1u;
                s->bits++;
                s->step = G1_HT12X_SAVE;
            } else if(G1_DD(s->te_last, G1_HT12X_TE_SHORT) < G1_HT12X_TE_DELTA &&
                      G1_DD(dur, G1_HT12X_TE_LONG) < G1_HT12X_TE_DELTA * 2u) {
                s->data = (s->data << 1) | 0u;
                s->bits++;
                s->step = G1_HT12X_SAVE;
            } else {
                s->step = G1_HT12X_RESET;
            }
        } else {
            s->step = G1_HT12X_RESET;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* MegaCode (megacode.c)                                                */
/* ------------------------------------------------------------------ */

#define G1_MEGA_TE 1000u
#define G1_MEGA_TE_DELTA 200u
#define G1_MEGA_MIN_BITS 24u

typedef struct {
    uint32_t step;
    uint32_t te_last;
    uint64_t data;
    uint8_t bits;
    uint8_t last_bit;
    g1_acc_t* acc;
} g1_mega_t;

enum { G1_MEGA_RESET = 0, G1_MEGA_START, G1_MEGA_SAVE, G1_MEGA_CHECK };

static void g1_mega_feed(void* ctx, uint8_t level, uint32_t dur) {
    g1_mega_t* s = (g1_mega_t*)ctx;
    switch(s->step) {
    case G1_MEGA_RESET:
        if(!level && G1_DD(dur, G1_MEGA_TE * 13u) < G1_MEGA_TE_DELTA * 17u) {
            s->step = G1_MEGA_START;
        }
        break;
    case G1_MEGA_START:
        if(level && G1_DD(dur, G1_MEGA_TE) < G1_MEGA_TE_DELTA) {
            s->step = G1_MEGA_SAVE;
            s->data = 1u; /* start bit + implicit bit add (1) */
            s->bits = 1;
            s->last_bit = 1;
        } else {
            s->step = G1_MEGA_RESET;
        }
        break;
    case G1_MEGA_SAVE:
        if(!level) {
            if(dur >= G1_MEGA_TE * 10u) {
                s->step = G1_MEGA_RESET;
                if(s->bits == G1_MEGA_MIN_BITS) {
                    g1_acc_add(s->acc, "MegaCode", s->data, s->bits, (uint16_t)G1_MEGA_TE);
                }
                break;
            }
            if(!s->last_bit) {
                s->te_last = dur - G1_MEGA_TE * 3u;
            } else {
                s->te_last = dur;
            }
            s->step = G1_MEGA_CHECK;
        } else {
            s->step = G1_MEGA_RESET;
        }
        break;
    case G1_MEGA_CHECK:
        if(level) {
            if(G1_DD(s->te_last, G1_MEGA_TE * 5u) < G1_MEGA_TE_DELTA * 5u &&
               G1_DD(dur, G1_MEGA_TE) < G1_MEGA_TE_DELTA) {
                s->data = (s->data << 1) | 1u;
                s->bits++;
                s->last_bit = 1;
                s->step = G1_MEGA_SAVE;
            } else if(G1_DD(s->te_last, G1_MEGA_TE * 2u) < G1_MEGA_TE_DELTA * 2u &&
                      G1_DD(dur, G1_MEGA_TE) < G1_MEGA_TE_DELTA) {
                s->data = (s->data << 1) | 0u;
                s->bits++;
                s->last_bit = 0;
                s->step = G1_MEGA_SAVE;
            } else {
                s->step = G1_MEGA_RESET;
            }
        } else {
            s->step = G1_MEGA_RESET;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Mastercode (mastercode.c)                                            */
/* ------------------------------------------------------------------ */

#define G1_MASTER_TE_SHORT 1072u
#define G1_MASTER_TE_LONG 2145u
#define G1_MASTER_TE_DELTA 150u
#define G1_MASTER_MIN_BITS 36u

typedef struct {
    uint32_t step;
    uint32_t te_last;
    uint64_t data;
    uint8_t bits;
    g1_acc_t* acc;
} g1_master_t;

enum { G1_MASTER_RESET = 0, G1_MASTER_SAVE, G1_MASTER_CHECK };

static void g1_master_feed(void* ctx, uint8_t level, uint32_t dur) {
    g1_master_t* s = (g1_master_t*)ctx;
    switch(s->step) {
    case G1_MASTER_RESET:
        if(!level && G1_DD(dur, G1_MASTER_TE_SHORT * 15u) < G1_MASTER_TE_DELTA * 15u) {
            s->step = G1_MASTER_SAVE;
            s->data = 0;
            s->bits = 0;
        }
        break;
    case G1_MASTER_SAVE:
        if(level) {
            s->te_last = dur;
            s->step = G1_MASTER_CHECK;
        } else {
            s->step = G1_MASTER_RESET;
        }
        break;
    case G1_MASTER_CHECK:
        if(!level) {
            if(G1_DD(s->te_last, G1_MASTER_TE_SHORT) < G1_MASTER_TE_DELTA &&
               G1_DD(dur, G1_MASTER_TE_LONG) < G1_MASTER_TE_DELTA * 8u) {
                s->data = (s->data << 1) | 0u;
                s->bits++;
                s->step = G1_MASTER_SAVE;
            } else if(G1_DD(s->te_last, G1_MASTER_TE_LONG) < G1_MASTER_TE_DELTA * 8u &&
                      G1_DD(dur, G1_MASTER_TE_SHORT) < G1_MASTER_TE_DELTA) {
                s->data = (s->data << 1) | 1u;
                s->bits++;
                s->step = G1_MASTER_SAVE;
            } else if(G1_DD(dur, G1_MASTER_TE_SHORT * 15u) < G1_MASTER_TE_DELTA * 15u) {
                if(G1_DD(s->te_last, G1_MASTER_TE_SHORT) < G1_MASTER_TE_DELTA) {
                    s->data = (s->data << 1) | 0u;
                    s->bits++;
                } else if(G1_DD(s->te_last, G1_MASTER_TE_LONG) < G1_MASTER_TE_DELTA * 8u) {
                    s->data = (s->data << 1) | 1u;
                    s->bits++;
                } else {
                    s->step = G1_MASTER_RESET;
                }
                if(s->bits == G1_MASTER_MIN_BITS) {
                    g1_acc_add(s->acc, "Mastercode", s->data, s->bits,
                               (uint16_t)G1_MASTER_TE_SHORT);
                }
                s->step = G1_MASTER_SAVE;
                s->data = 0;
                s->bits = 0;
            } else {
                s->step = G1_MASTER_RESET;
            }
        } else {
            s->step = G1_MASTER_RESET;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Group entry                                                          */
/* ------------------------------------------------------------------ */

static void g1_fill(g1_acc_t* acc, triada_proto_extra_t* out) {
    out->valid = true;
    strncpy(out->protocol, acc->name, sizeof(out->protocol) - 1u);
    out->protocol[sizeof(out->protocol) - 1u] = '\0';
    out->key = acc->key;
    out->bit_count = acc->bits;
    out->te_us = acc->te;
    out->repeats = acc->repeats ? acc->repeats : 1u;
    out->sync_ratio = 0;
}

bool triada_proto_g1_analyze(const uint16_t* d, size_t count, uint8_t first_level,
                             triada_proto_extra_t* out) {
    if(out == NULL) return false;
    memset(out, 0, sizeof(*out));
    if(d == NULL || count == 0u) return false;

    g1_acc_t acc;

    {
        g1_holtek_t st;
        memset(&st, 0, sizeof(st));
        memset(&acc, 0, sizeof(acc));
        st.acc = &acc;
        g1_run(d, count, first_level, &acc, g1_holtek_feed, &st);
        if(acc.have) {
            g1_fill(&acc, out);
            return true;
        }
    }
    {
        g1_ht12x_t st;
        memset(&st, 0, sizeof(st));
        memset(&acc, 0, sizeof(acc));
        st.acc = &acc;
        g1_run(d, count, first_level, &acc, g1_ht12x_feed, &st);
        if(acc.have) {
            g1_fill(&acc, out);
            return true;
        }
    }
    {
        g1_mega_t st;
        memset(&st, 0, sizeof(st));
        memset(&acc, 0, sizeof(acc));
        st.acc = &acc;
        g1_run(d, count, first_level, &acc, g1_mega_feed, &st);
        if(acc.have) {
            g1_fill(&acc, out);
            return true;
        }
    }
    {
        g1_master_t st;
        memset(&st, 0, sizeof(st));
        memset(&acc, 0, sizeof(acc));
        st.acc = &acc;
        g1_run(d, count, first_level, &acc, g1_master_feed, &st);
        if(acc.have) {
            g1_fill(&acc, out);
            return true;
        }
    }
    return false;
}
