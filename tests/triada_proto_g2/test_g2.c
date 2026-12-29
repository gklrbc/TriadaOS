/* test_g2.c - host tests for triada_proto_g2 (MSVC, pure C11).
 *
 * On-air frames are synthesized with faithful ports of the Momentum
 * ENCODER get_upload() layout for each protocol of group 2:
 *   CAME Atomo    header H 15*te_long + L 10*te_long (12 ms variant),
 *                 start bits H te_long + L te_short, Manchester over the
 *                 inverted 60 low bits, finish, pause LOW >= frame end
 *   CAME TWEE     Manchester over 54 inverted bits, pause LOW 51*te_long
 *   Faac SLH      preamble H/L 2*te_long, 64 bits (1: H te_long + L te_short,
 *                 0: H te_short + L te_long), frames back-to-back
 *   Alutech AT-4N 12 short preamble pairs (last LOW = 10*te_short), 64 data
 *                 + 8 crc bits (1: H te_short + L te_long, 0: inverted),
 *                 last LOW extended by 20*te_long
 * The encoder's LevelDuration list is merged over equal adjacent levels
 * (physically accurate), optionally jittered +-10..15 % (tight headers less),
 * and fed to the analyzer as an alternating uint16_t duration list that
 * starts at first_level (0: leading idle LOW, 1: leading HIGH pulse).
 */
#include "triada_proto_extra.h"

#include <stdio.h>
#include <string.h>

static int g_checks = 0;
static int g_failed = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        g_checks++;                                                     \
        if(!(cond)) {                                                   \
            g_failed++;                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                               \
    } while(0)

/* ------------------------------------------------------------------ */
/* RNG (xorshift32, deterministic)                                     */
/* ------------------------------------------------------------------ */

static uint32_t g_rng = 0x1234ABCDu;
static uint32_t trnd(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

/* ------------------------------------------------------------------ */
/* Capture builder: staged (level,duration) -> merged uint16_t list    */
/* ------------------------------------------------------------------ */

#define SCAP_MAX 8192

static uint16_t t_cap[SCAP_MAX];
static size_t t_cap_n = 0;

static uint8_t t_sl[SCAP_MAX];
static uint32_t t_sd[SCAP_MAX];
static size_t t_sn = 0;

static int t_jit = 0; /* jitter enabled */

static uint32_t t_jdur(uint32_t dur, int lo, int hi) {
    int span, mag, pct;
    if (!t_jit || hi <= 0) {
        return dur;
    }
    span = hi - lo + 1;
    mag = lo + (int)(trnd() % (uint32_t)span);
    pct = (int)(trnd() & 1u) ? mag : -mag;
    return dur * (uint32_t)(100 + pct) / 100u;
}

static void sapp(unsigned level, uint32_t dur, int lo, int hi) {
    if (t_sn >= SCAP_MAX) {
        return;
    }
    t_sl[t_sn] = (uint8_t)(level & 1u);
    t_sd[t_sn] = t_jdur(dur, lo, hi);
    t_sn++;
}

/* Extend the last staged LOW duration in place (encoder-style "index-1
 * duration += gap"). */
static void sextend_last(uint32_t add_us) {
    if (t_sn > 0) {
        t_sd[t_sn - 1u] += add_us;
    }
}

/* Merge equal adjacent levels, clamp to uint16_t, verify the merged list
 * strictly alternates starting at first_level, store it into t_cap. */
static uint8_t t_mlvl[SCAP_MAX]; /* level of each merged element */

static void sfinish(uint8_t fl) {
    uint8_t prev_lvl = 0u;
    uint32_t acc = 0u;
    int started = 0;
    size_t i;

    CHECK(t_sn > 0);
    CHECK((t_sl[0] & 1u) == (fl & 1u)); /* first staged element = first_level */

    t_cap_n = 0;
    for (i = 0; i < t_sn; i++) {
        uint8_t lvl = (uint8_t)(t_sl[i] & 1u);
        if (started && lvl == prev_lvl) {
            acc += t_sd[i]; /* merge same-level neighbours */
        } else {
            if (started) {
                t_cap[t_cap_n] = (uint16_t)((acc > 65535u) ? 65535u : acc);
                t_mlvl[t_cap_n] = prev_lvl;
                t_cap_n++;
            }
            prev_lvl = lvl;
            acc = t_sd[i];
            started = 1;
        }
    }
    if (started) {
        t_cap[t_cap_n] = (uint16_t)((acc > 65535u) ? 65535u : acc);
        t_mlvl[t_cap_n] = prev_lvl;
        t_cap_n++;
    }
    CHECK(t_cap_n > 0);
    /* merged list must start at fl and strictly alternate (analyze() derives
     * level i as first_level XOR (i & 1)) */
    for (i = 0; i < t_cap_n; i++) {
        CHECK(t_mlvl[i] == (uint8_t)((fl ^ (i & 1u)) & 1u));
    }
}

/* ------------------------------------------------------------------ */
/* Manchester encoder (components/toolbox/manchester_encoder.c port)   */
/* ------------------------------------------------------------------ */

typedef struct {
    int prev_bit;
    unsigned step;
} tmen_t;

static void tmen_reset(tmen_t* e) {
    e->step = 0u;
    e->prev_bit = 0;
}

static int tmen_advance(tmen_t* e, int curr_bit, unsigned* result) {
    int advance = 0;
    switch (e->step) {
    case 0u:
        e->prev_bit = curr_bit;
        *result = (e->prev_bit != 0) ? 0u /*ShortLow*/ : 3u /*ShortHigh*/;
        e->step = 1u;
        advance = 1;
        break;
    case 1u:
        *result = (unsigned)((e->prev_bit << 1) + curr_bit);
        if (curr_bit == e->prev_bit) {
            e->step = 2u;
        } else {
            e->prev_bit = curr_bit;
            advance = 1;
        }
        break;
    case 2u:
        *result = (curr_bit != 0) ? 0u /*ShortLow*/ : 3u /*ShortHigh*/;
        e->prev_bit = curr_bit;
        e->step = 1u;
        advance = 1;
        break;
    default:
        break;
    }
    return advance;
}

static unsigned tmen_finish(tmen_t* e) {
    e->step = 0u;
    return (unsigned)((e->prev_bit << 1) + e->prev_bit);
}

/* emit an encoder result: bit1 = level; halves with equal bits are short
 * (ShortLow 00 / ShortHigh 11), differing bits are long (LongLow 01 /
 * LongHigh 10) */
static void semi(unsigned res, uint16_t ts, uint16_t tl, int lo, int hi) {
    unsigned lvl = (res >> 1u) & 1u;
    unsigned len = res & 1u;
    uint32_t dur = (lvl == len) ? (uint32_t)ts : (uint32_t)tl;
    sapp(lvl, dur, lo, hi);
}

/* ------------------------------------------------------------------ */
/* Test vectors                                                        */
/* ------------------------------------------------------------------ */

/* Real capture values from the Momentum source comments (these are decoded
 * generic.data values, i.e. known-good round-trip frames): */
static const uint64_t AT1 = 0x1FAFEF3ED0F7D9EFull; /* CAME Atomo */
static const uint64_t AT2 = 0x185FCC1531EE86E7ull;
static const uint64_t TW1 = 0x003FFF72E04A6FEEull; /* CAME TWEE */
static const uint64_t TW2 = 0x003FFF72D17B5EDDull;
/* Synthetic Faac SLH fix/hop words (delivery is bit-count gated): */
static const uint64_t FA1 = 0x0AB8891F1A2B3C4Dull;
static const uint64_t FA2 = 0x0AB8892E5F4E3D2Cull;
/* Synthetic Alutech data/crc fields (crc is not part of delivery): */
static const uint64_t AL1 = 0x123456789ABCDEF0ull;
static const uint64_t AL2 = 0x0FEDCBA987654321ull;
static const uint8_t ALC1 = 0xA5u;
static const uint8_t ALC2 = 0x3Cu;

static triada_proto_extra_t t_out;

/* ------------------------------------------------------------------ */
/* Protocol frame builders (faithful get_upload() ports)               */
/* ------------------------------------------------------------------ */

/* CAME Atomo: te 600/1200. Header LOW 12 ms (TOP44RBN variant that fits the
 * uint16_t capture format), start bits, 60 manchester halves per frame. */
static void b_atomo(uint8_t fl, const uint64_t* keys, size_t nk, int jit) {
    tmen_t enc;
    unsigned res;
    size_t k;
    int i;

    t_sn = 0;
    t_jit = jit;
    if (fl == 0u) {
        sapp(0u, 12000u, 10, 15); /* idle LOW = 10*te_long header */
    } else {
        sapp(1u, 18000u, 10, 15); /* encoder header HIGH 15*te_long */
        sapp(0u, 12000u, 10, 15); /* header LOW */
    }
    for (k = 0; k < nk; k++) {
        tmen_reset(&enc);
        sapp(1u, 1200u, 10, 15); /* start bit H te_long */
        sapp(0u, 600u, 10, 15);  /* start bit L te_short */
        for (i = 60; i > 0; i--) {
            unsigned bit = (unsigned)(((~keys[k]) >> (i - 1)) & 1ull); /* !bit_read */
            if (!tmen_advance(&enc, (int)bit, &res)) {
                semi(res, 600u, 1200u, 10, 15);
                (void)tmen_advance(&enc, (int)bit, &res);
            }
            semi(res, 600u, 1200u, 10, 15);
        }
        res = tmen_finish(&enc);
        if ((res & 2u) != 0u) {
            semi(res, 600u, 1200u, 10, 15);
        }
        sapp(0u, 12000u, 10, 15); /* pause: frame end (and next header) */
    }
    sfinish(fl);
}

/* CAME TWEE: te 500/1000, 54 inverted bits per parcel, pause 51*te_long.
 * Header jitter is capped at +-9 % (51000 +- 5000 tolerance). */
static void b_twee(uint8_t fl, const uint64_t* keys, size_t nk, int jit) {
    tmen_t enc;
    unsigned res;
    size_t k;
    int i;

    t_sn = 0;
    t_jit = jit;
    if (fl == 0u) {
        sapp(0u, 51000u, 5, 9); /* idle LOW = header pause */
    } else {
        /* capture trimmed mid-parcel: a few stray halves, decoder not armed */
        sapp(1u, 500u, 10, 15);
        sapp(0u, 500u, 10, 15);
        sapp(1u, 500u, 10, 15);
        sapp(0u, 51000u, 5, 9); /* header pause */
    }
    for (k = 0; k < nk; k++) {
        tmen_reset(&enc);
        for (i = 54; i > 0; i--) {
            unsigned bit = (unsigned)(((~keys[k]) >> (i - 1)) & 1ull);
            if (!tmen_advance(&enc, (int)bit, &res)) {
                semi(res, 500u, 1000u, 10, 15);
                (void)tmen_advance(&enc, (int)bit, &res);
            }
            semi(res, 500u, 1000u, 10, 15);
        }
        res = tmen_finish(&enc);
        if ((res & 2u) != 0u) {
            semi(res, 500u, 1000u, 10, 15);
        }
        sapp(0u, 51000u, 5, 9); /* inter-parcel pause = header */
    }
    sfinish(fl);
}

/* Faac SLH: te 255/595. nbits allows the under-minimum-bit-count test. */
static void b_faac(uint8_t fl, const uint64_t* keys, size_t nk, int nbits, int jit) {
    size_t k;
    int i;

    t_sn = 0;
    t_jit = jit;
    if (fl == 0u) {
        sapp(0u, 2500u, 10, 15); /* idle LOW */
    }
    for (k = 0; k < nk; k++) {
        sapp(1u, 1190u, 10, 15); /* preamble */
        sapp(0u, 1190u, 10, 15);
        for (i = nbits; i > 0; i--) {
            unsigned bit = (unsigned)((keys[k] >> (i - 1)) & 1ull);
            if (bit != 0u) {
                sapp(1u, 595u, 10, 15);
                sapp(0u, 255u, 10, 15);
            } else {
                sapp(1u, 255u, 10, 15);
                sapp(0u, 595u, 10, 15);
            }
        }
    }
    /* trailing preamble flushes the last frame (next-frame HIGH on real air) */
    sapp(1u, 1190u, 10, 15);
    sapp(0u, 1190u, 10, 15);
    sfinish(fl);
}

/* Alutech AT-4N: te 400/800. total_bits < 72 for the truncation test. */
static void b_alutech(uint8_t fl, const uint64_t* keys, const uint8_t* crcs, size_t nk,
                      int total_bits, int jit) {
    size_t k;
    int i;

    t_sn = 0;
    t_jit = jit;
    if (fl == 0u) {
        sapp(0u, 3000u, 10, 15); /* idle LOW */
    }
    for (k = 0; k < nk; k++) {
        for (i = 0; i < 12; i++) {
            sapp(1u, 400u, 10, 15);
            sapp(0u, (i == 11) ? 4000u : 400u, 10, 15); /* last LOW = 10*te_short */
        }
        for (i = 64; i > 0; i--) {
            unsigned bit = (unsigned)((keys[k] >> (i - 1)) & 1ull);
            if (bit != 0u) {
                sapp(1u, 400u, 10, 15);
                sapp(0u, 800u, 10, 15);
            } else {
                sapp(1u, 800u, 10, 15);
                sapp(0u, 400u, 10, 15);
            }
        }
        {
            int crc_bits = total_bits - 64;
            if (crc_bits > 8) {
                crc_bits = 8;
            }
            for (i = 8; crc_bits > 0; i--, crc_bits--) {
                unsigned bit = (unsigned)((crcs[k] >> (i - 1)) & 1ull);
                if (bit != 0u) {
                    sapp(1u, 400u, 10, 15);
                    sapp(0u, 800u, 10, 15);
                } else {
                    sapp(1u, 800u, 10, 15);
                    sapp(0u, 400u, 10, 15);
                }
            }
        }
        sextend_last(16000u); /* inter-frame silence (20*te_long) */
    }
    sfinish(fl);
}

/* ------------------------------------------------------------------ */
/* Protocol test suites                                                */
/* ------------------------------------------------------------------ */

static void test_atomo(void) {
    const uint64_t keys3[3] = { AT1, AT1, AT1 };
    const uint64_t keys_roll[3] = { AT1, AT2, AT1 };

    printf("== CAME Atomo ==\n");

    /* basic decode, leading idle LOW (first_level = 0) */
    b_atomo(0u, &AT1, 1u, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid);
    CHECK(strcmp(t_out.protocol, "CAME Atomo") == 0);
    CHECK(t_out.key == AT1);
    CHECK(t_out.bit_count == 62u);
    CHECK(t_out.te_us == 600u);
    CHECK(t_out.repeats == 1u);
    CHECK(t_out.sync_ratio == 20u); /* 12000 / 600 */

    /* basic decode, capture starts with a HIGH pulse (first_level = 1) */
    b_atomo(1u, &AT1, 1u, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 1u, &t_out));
    CHECK(t_out.valid);
    CHECK(strcmp(t_out.protocol, "CAME Atomo") == 0);
    CHECK(t_out.key == AT1);
    CHECK(t_out.bit_count == 62u);
    CHECK(t_out.te_us == 600u);

    /* 3 identical frames -> repeats == 3 */
    b_atomo(0u, keys3, 3u, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid);
    CHECK(t_out.key == AT1);
    CHECK(t_out.repeats == 3u);

    /* rolling parcels A,B,A -> key of the first, repeats == 2 */
    b_atomo(0u, keys_roll, 3u, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.key == AT1);
    CHECK(t_out.repeats == 2u);

    /* a second key decodes to its own value */
    b_atomo(0u, &AT2, 1u, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.key == AT2);
    CHECK(t_out.bit_count == 62u);

    /* +-10..15 % jitter still decodes (5 seeded rounds) */
    {
        int t;
        for (t = 0; t < 5; t++) {
            b_atomo(0u, &AT1, 1u, 1);
            CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
            CHECK(t_out.valid && t_out.key == AT1 && t_out.bit_count == 62u);
        }
    }

    /* truncated frame (header + start bits + ~12 manchester cells) */
    {
        int i3;
        t_sn = 0;
        t_jit = 0;
        sapp(0u, 12000u, 0, 0);
        sapp(1u, 1200u, 0, 0);
        sapp(0u, 600u, 0, 0);
        for (i3 = 0; i3 < 12; i3++) {
            sapp(1u, 600u, 0, 0);
            sapp(0u, 600u, 0, 0);
        }
        sapp(0u, 12000u, 0, 0);
        sfinish(0u);
    }
    memset(&t_out, 0xAA, sizeof(t_out));
    CHECK(!triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid == false);

    /* wrong header: LOW that matches no Atomo header window */
    t_sn = 0;
    t_jit = 0;
    sapp(0u, 30000u, 0, 0);
    sapp(1u, 1200u, 0, 0);
    sapp(0u, 600u, 0, 0);
    sapp(1u, 600u, 0, 0);
    sapp(0u, 600u, 0, 0);
    sapp(0u, 12000u, 0, 0);
    sfinish(0u);
    memset(&t_out, 0xAA, sizeof(t_out));
    CHECK(!triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid == false);
}

static void test_twee(void) {
    const uint64_t keys3[3] = { TW1, TW1, TW1 };
    const uint64_t keys2[2] = { TW1, TW1 };
    const uint64_t keys_roll[3] = { TW1, TW2, TW1 };

    printf("== CAME TWEE ==\n");

    b_twee(0u, &TW1, 1u, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid);
    CHECK(strcmp(t_out.protocol, "CAME TWEE") == 0);
    CHECK(t_out.key == TW1);
    CHECK(t_out.bit_count == 54u);
    CHECK(t_out.te_us == 500u);
    CHECK(t_out.repeats == 1u);
    CHECK(t_out.sync_ratio == 102u); /* 51000 / 500 */

    /* first_level = 1: capture starts with stray halves, first parcel is
     * undecodable, header pause + following parcels decode */
    b_twee(1u, keys2, 2u, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 1u, &t_out));
    CHECK(t_out.valid);
    CHECK(strcmp(t_out.protocol, "CAME TWEE") == 0);
    CHECK(t_out.key == TW1);
    CHECK(t_out.bit_count == 54u);
    CHECK(t_out.te_us == 500u);
    CHECK(t_out.repeats == 2u);

    b_twee(0u, keys3, 3u, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid);
    CHECK(t_out.key == TW1);
    CHECK(t_out.repeats == 3u);

    b_twee(0u, keys_roll, 3u, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.key == TW1);
    CHECK(t_out.repeats == 2u);

    b_twee(0u, &TW2, 1u, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.key == TW2);
    CHECK(t_out.bit_count == 54u);

    {
        int t;
        for (t = 0; t < 5; t++) {
            b_twee(0u, &TW1, 1u, 1);
            CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
            CHECK(t_out.valid && t_out.key == TW1 && t_out.bit_count == 54u);
        }
    }

    /* truncated parcel */
    {
        int i;
        t_sn = 0;
        t_jit = 0;
        sapp(0u, 51000u, 0, 0);
        for (i = 0; i < 10; i++) {
            sapp(1u, 500u, 0, 0);
            sapp(0u, 500u, 0, 0);
        }
        sapp(0u, 51000u, 0, 0);
        sfinish(0u);
    }
    memset(&t_out, 0xAA, sizeof(t_out));
    CHECK(!triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid == false);

    /* wrong header LOW */
    t_sn = 0;
    t_jit = 0;
    sapp(0u, 30000u, 0, 0);
    sapp(1u, 500u, 0, 0);
    sapp(0u, 500u, 0, 0);
    sapp(0u, 51000u, 0, 0);
    sfinish(0u);
    memset(&t_out, 0xAA, sizeof(t_out));
    CHECK(!triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid == false);
}

static void test_faac(void) {
    const uint64_t keys3[3] = { FA1, FA1, FA1 };
    const uint64_t keys_roll[3] = { FA1, FA2, FA1 };

    printf("== Faac SLH ==\n");

    b_faac(0u, &FA1, 1u, 64, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid);
    CHECK(strcmp(t_out.protocol, "Faac SLH") == 0);
    CHECK(t_out.key == FA1);
    CHECK(t_out.bit_count == 64u);
    CHECK(t_out.te_us == 255u);
    CHECK(t_out.repeats == 1u);
    CHECK(t_out.sync_ratio == 5u); /* round(2*595 / 255) */

    /* first_level = 1: capture starts with the preamble HIGH */
    b_faac(1u, &FA1, 1u, 64, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 1u, &t_out));
    CHECK(t_out.valid);
    CHECK(strcmp(t_out.protocol, "Faac SLH") == 0);
    CHECK(t_out.key == FA1);
    CHECK(t_out.bit_count == 64u);
    CHECK(t_out.te_us == 255u);

    /* 3 back-to-back frames: each is flushed by the next preamble HIGH */
    b_faac(0u, keys3, 3u, 64, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid);
    CHECK(t_out.key == FA1);
    CHECK(t_out.repeats == 3u);

    b_faac(0u, keys_roll, 3u, 64, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.key == FA1);
    CHECK(t_out.repeats == 2u);

    b_faac(0u, &FA2, 1u, 64, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.key == FA2);
    CHECK(t_out.bit_count == 64u);

    {
        int t;
        for (t = 0; t < 5; t++) {
            b_faac(0u, &FA1, 1u, 64, 1);
            CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
            CHECK(t_out.valid && t_out.key == FA1 && t_out.bit_count == 64u);
        }
    }

    /* bits under the minimum: 63 bits + terminator -> not delivered */
    b_faac(0u, &FA1, 1u, 63, 0);
    memset(&t_out, 0xAA, sizeof(t_out));
    CHECK(!triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid == false);

    /* wrong preamble width: H 600 does not match 2*te_long +- 3*te_delta */
    {
        int i;
        t_sn = 0;
        t_jit = 0;
        sapp(0u, 2500u, 0, 0);
        sapp(1u, 600u, 0, 0);
        sapp(0u, 600u, 0, 0);
        for (i = 64; i > 0; i--) {
            sapp(1u, 595u, 0, 0);
            sapp(0u, 255u, 0, 0);
        }
        sapp(1u, 1190u, 0, 0);
        sapp(0u, 1190u, 0, 0);
        sfinish(0u);
    }
    memset(&t_out, 0xAA, sizeof(t_out));
    CHECK(!triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid == false);

    /* a silent gap after the frame kills it before the next preamble
     * (SaveDuration on LOW -> Reset, reference behavior) */
    {
        int i;
        t_sn = 0;
        t_jit = 0;
        sapp(0u, 2500u, 0, 0);
        sapp(1u, 1190u, 0, 0);
        sapp(0u, 1190u, 0, 0);
        for (i = 64; i > 0; i--) {
            sapp(1u, 595u, 0, 0);
            sapp(0u, 255u, 0, 0);
        }
        sapp(0u, 20000u, 0, 0); /* gap */
        sapp(1u, 1190u, 0, 0);
        sapp(0u, 1190u, 0, 0);
        sfinish(0u);
    }
    memset(&t_out, 0xAA, sizeof(t_out));
    CHECK(!triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid == false);
}

static void test_alutech(void) {
    const uint64_t keys_roll[3] = { AL1, AL2, AL1 };
    const uint8_t crcs_roll[3] = { ALC1, ALC2, ALC1 };
    const uint64_t keys_same[3] = { AL1, AL1, AL1 };
    const uint8_t crcs_same[3] = { ALC1, ALC1, ALC1 };

    printf("== Alutech AT-4N ==\n");

    b_alutech(0u, &AL1, &ALC1, 1u, 72, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid);
    CHECK(strcmp(t_out.protocol, "Alutech AT-4N") == 0);
    CHECK(t_out.key == AL1);
    CHECK(t_out.bit_count == 72u);
    CHECK(t_out.te_us == 400u);
    CHECK(t_out.repeats == 1u);
    CHECK(t_out.sync_ratio == 10u); /* 4000 / 400 */

    /* first_level = 1: capture starts with the first preamble HIGH */
    b_alutech(1u, &AL1, &ALC1, 1u, 72, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 1u, &t_out));
    CHECK(t_out.valid);
    CHECK(strcmp(t_out.protocol, "Alutech AT-4N") == 0);
    CHECK(t_out.key == AL1);
    CHECK(t_out.bit_count == 72u);
    CHECK(t_out.te_us == 400u);

    /* rolling K1,K2,K1: the reference re-delivers after a differing frame,
     * so the first key is seen twice */
    b_alutech(0u, keys_roll, crcs_roll, 3u, 72, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid);
    CHECK(t_out.key == AL1);
    CHECK(t_out.repeats == 2u);

    /* identical repeats are delivered once (reference dedup check) */
    b_alutech(0u, keys_same, crcs_same, 3u, 72, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid);
    CHECK(t_out.key == AL1);
    CHECK(t_out.repeats == 1u);

    b_alutech(0u, &AL2, &ALC2, 1u, 72, 0);
    CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.key == AL2);
    CHECK(t_out.bit_count == 72u);

    {
        int t;
        for (t = 0; t < 5; t++) {
            b_alutech(0u, &AL1, &ALC1, 1u, 72, 1);
            CHECK(triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
            CHECK(t_out.valid && t_out.key == AL1 && t_out.bit_count == 72u);
        }
    }

    /* short preamble: only 6 pulses (< 10) -> header never found */
    {
        int i;
        t_sn = 0;
        t_jit = 0;
        sapp(0u, 3000u, 0, 0);
        for (i = 0; i < 6; i++) {
            sapp(1u, 400u, 0, 0);
            sapp(0u, (i == 5) ? 4000u : 400u, 0, 0);
        }
        for (i = 64; i > 0; i--) {
            sapp(1u, 400u, 0, 0);
            sapp(0u, 800u, 0, 0);
        }
        sapp(1u, 400u, 0, 0);
        sapp(0u, 16800u, 0, 0);
        sfinish(0u);
    }
    memset(&t_out, 0xAA, sizeof(t_out));
    CHECK(!triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid == false);

    /* truncated: preamble + 64 data + 6 of 8 crc bits -> 71 != 72 */
    b_alutech(0u, &AL1, &ALC1, 1u, 70, 0);
    memset(&t_out, 0xAA, sizeof(t_out));
    CHECK(!triada_proto_g2_analyze(t_cap, t_cap_n, 0u, &t_out));
    CHECK(t_out.valid == false);
}

/* ------------------------------------------------------------------ */
/* Edge cases and noise                                                */
/* ------------------------------------------------------------------ */

static void test_edges(void) {
    printf("== edge cases ==\n");

    b_atomo(0u, &AT1, 1u, 0);

    /* out == NULL is safe and rejected */
    CHECK(!triada_proto_g2_analyze(t_cap, t_cap_n, 0u, NULL));

    /* NULL data */
    memset(&t_out, 0xAA, sizeof(t_out));
    CHECK(!triada_proto_g2_analyze(NULL, 100u, 0u, &t_out));
    CHECK(t_out.valid == false);
    CHECK(t_out.protocol[0] == '\0');
    CHECK(t_out.key == 0u);
    CHECK(t_out.bit_count == 0u);
    CHECK(t_out.te_us == 0u);
    CHECK(t_out.repeats == 0u);
    CHECK(t_out.sync_ratio == 0u);

    /* count = 0 */
    memset(&t_out, 0xAA, sizeof(t_out));
    CHECK(!triada_proto_g2_analyze(t_cap, 0u, 0u, &t_out));
    CHECK(t_out.valid == false);

    /* count = 1 */
    t_cap[0] = 500u;
    memset(&t_out, 0xAA, sizeof(t_out));
    CHECK(!triada_proto_g2_analyze(t_cap, 1u, 0u, &t_out));
    CHECK(t_out.valid == false);

    /* count = 5 */
    t_cap[1] = 1200u;
    t_cap[2] = 600u;
    t_cap[3] = 600u;
    t_cap[4] = 1200u;
    memset(&t_out, 0xAA, sizeof(t_out));
    CHECK(!triada_proto_g2_analyze(t_cap, 5u, 0u, &t_out));
    CHECK(t_out.valid == false);
    CHECK(!triada_proto_g2_analyze(t_cap, 5u, 1u, &t_out));
}

static void test_noise(void) {
    int bad0 = 0;
    int bad1 = 0;
    int t;

    printf("== noise ==\n");
    for (t = 0; t < 300; t++) {
        size_t n = 40u + (trnd() % 500u);
        size_t i;
        for (i = 0; i < n; i++) {
            t_cap[i] = (uint16_t)(80u + (trnd() % 29920u));
        }
        memset(&t_out, 0xAA, sizeof(t_out));
        if (triada_proto_g2_analyze(t_cap, n, 0u, &t_out)) {
            bad0++;
        }
        memset(&t_out, 0xAA, sizeof(t_out));
        if (triada_proto_g2_analyze(t_cap, n, 1u, &t_out)) {
            bad1++;
        }
    }
    printf("noise: %d/300 false positives at fl=0, %d/300 at fl=1\n", bad0, bad1);
    CHECK(bad0 == 0);
    CHECK(bad1 == 0);
}

int main(void) {
    test_atomo();
    test_twee();
    test_faac();
    test_alutech();
    test_edges();
    test_noise();
    printf("triada_proto_g2 tests: %d checks, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
