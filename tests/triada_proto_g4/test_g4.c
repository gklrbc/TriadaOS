/* Host tests for triada_proto_g4 (LinearDelta3 / Intertechno_V3 / Doitrand /
 * Elplast).
 *
 * On-air frames are synthesized from the Momentum ENCODER get_upload()
 * layouts (header, start bit, bits MSB-first, inter-frame gaps and trailing
 * idles), so the analyzer timings are verified against the reference
 * encoders. Expected decode results follow the reference DECODER feed()
 * state machines ported in triada_proto_g4.c - including their repeat
 * chaining quirks (LinearDelta3 reports a word only on the second identical
 * decode and re-fires on every third burst word; Intertechno_V3 re-syncs
 * through its sync pair so every frame of a burst reports; Elplast has no
 * header, so after each report it skips one frame while re-arming its gap
 * window).
 *
 * Jitter tests apply +-10..15% per element where the decoder windows allow;
 * each element is clamped to its own reference tolerance (e.g. the
 * LinearDelta3 7*TE gap only tolerates ~4%, the guard re-arms the header
 * window so it is clamped to +-5%). */

#include <stdio.h>
#include <string.h>

#include "triada_proto_extra.h"

static int g_checks = 0;
static int g_failed = 0;
static int g_build_err = 0;
static uint32_t g_jflip = 0;

#define CHECK(cond) \
    do { \
        g_checks++; \
        if(!(cond)) { \
            g_failed++; \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while(0)

#define CAP_MAX 2048u

typedef struct {
    uint16_t d[CAP_MAX];
    size_t n;
    int last_level;
    int first_level;
} cap_t;

static cap_t g_cap;

static void cap_reset(cap_t* c) {
    c->n = 0u;
    c->last_level = -1;
    c->first_level = -1;
}

static void cap_put(cap_t* c, int level, uint32_t us) {
    if(c->n >= CAP_MAX) {
        g_build_err++;
        return;
    }
    if(us == 0u) {
        us = 1u;
    }
    if(us > 65535u) {
        us = 65535u;
    }
    if(c->n > 0u && level == c->last_level) {
        g_build_err++; /* builders must produce alternating levels */
    }
    if(c->n == 0u) {
        c->first_level = level;
    }
    c->d[c->n] = (uint16_t)us;
    c->n++;
    c->last_level = level;
}

static void cap_lo(cap_t* c, uint32_t us) {
    cap_put(c, 0, us);
}

static void cap_hi(cap_t* c, uint32_t us) {
    cap_put(c, 1, us);
}

/* Deterministic +-pct jitter, clamped to the element's decoder tolerance. */
static uint32_t jitu(uint32_t base, unsigned jpct, unsigned cap_pct) {
    unsigned p = (jpct < cap_pct) ? jpct : cap_pct;
    uint32_t delta;
    uint32_t v;

    if(p == 0u) {
        return base;
    }
    delta = (base * p) / 100u;
    if(delta == 0u) {
        delta = 1u;
    }
    if((g_jflip++ & 1u) == 0u) {
        v = base + delta;
        return (v > 65535u) ? 65535u : v;
    }
    return (base > delta) ? (base - delta) : 1u;
}

/* Run a logical capture (built starting at LOW) with the given polarity.
 * A 1 us element of the requested first level flips parity when needed, so
 * first_level=1 cases start the list with a (1 us) HIGH pulse. */
static bool run_cap(const cap_t* c, uint8_t fl, triada_proto_extra_t* out) {
    uint16_t buf[CAP_MAX + 1u];
    size_t n = 0u;

    if(c->first_level != (int)(fl & 1u)) {
        buf[n++] = 1u;
    }
    memcpy(buf + n, c->d, c->n * sizeof(uint16_t));
    n += c->n;
    memset(out, 0xCD, sizeof(*out)); /* analyzer must clear *out */
    return triada_proto_g4_analyze(buf, n, fl, out);
}

static void ck_str(const char* tag, const char* got, const char* want) {
    g_checks++;
    if(strcmp(got, want) != 0) {
        g_failed++;
        printf("FAIL [%s] protocol '%s' != '%s'\n", tag, got, want);
    }
}

static void ck_u64(const char* tag, const char* what, unsigned long long got,
                   unsigned long long want) {
    g_checks++;
    if(got != want) {
        g_failed++;
        printf("FAIL [%s] %s %llu != %llu\n", tag, what, got, want);
    }
}

static void expect_match(const char* tag, const triada_proto_extra_t* o, const char* proto,
                         unsigned long long key, unsigned bits, unsigned te,
                         unsigned repeats) {
    ck_str(tag, o->protocol, proto);
    ck_u64(tag, "key", (unsigned long long)o->key, key);
    ck_u64(tag, "bit_count", o->bit_count, bits);
    ck_u64(tag, "te_us", o->te_us, te);
    ck_u64(tag, "repeats", o->repeats, repeats);
}

static void expect_no_match(const char* tag, bool ok, const triada_proto_extra_t* o) {
    CHECK(!ok);
    ck_u64(tag, "valid(cleared)", o->valid, 0u);
    ck_u64(tag, "protocol(cleared)", o->protocol[0], 0u);
    ck_u64(tag, "te_us(cleared)", o->te_us, 0u);
}

/* ------------------------------------------------------------------ */
/* Frame builders (Momentum encoder get_upload layouts)                 */
/* ------------------------------------------------------------------ */

/* LinearDelta3 word: 8 bits MSB-first starting at HIGH;
 * 1 = HIGH TE + LOW 7*TE, 0 = HIGH 4*TE + LOW 4*TE,
 * bit 0's LOW is the guard 73*TE_short (bit 0 = 1) / 70*TE_short (0). */
static void lin_frame_n(cap_t* c, uint32_t key, int nbits, unsigned jpct) {
    int i;
    int last_i = 8 - nbits;

    for(i = 7; i >= last_i; i--) {
        int last = (i == last_i);
        if(((key >> i) & 1u) != 0u) {
            cap_hi(c, jitu(500u, jpct, 20u));
            if(last) {
                cap_lo(c, jitu(36500u, jpct, 5u)); /* PT guard, bit 0 = 1 */
            } else {
                cap_lo(c, jitu(3500u, jpct, 4u));
            }
        } else {
            cap_hi(c, jitu(2000u, jpct, 7u));
            if(last) {
                cap_lo(c, jitu(35000u, jpct, 5u)); /* PT guard, bit 0 = 0 */
            } else {
                cap_lo(c, jitu(2000u, jpct, 7u));
            }
        }
    }
}

static void lin_frame(cap_t* c, uint32_t key, unsigned jpct) {
    lin_frame_n(c, key, 8, jpct);
}

/* Intertechno_V3 frame: HIGH TE + LOW 38*TE header, HIGH TE + LOW 10*TE
 * sync, then per bit: 1 = (H TE, L 5*TE, H TE, L TE),
 * 0 = (H TE, L TE, H TE, L 5*TE); 36-bit frames carry a dimming stroke
 * (H TE, L TE, H TE, L TE) in place of bit 8. */
static void it_frame_n(cap_t* c, unsigned long long key, int bits, unsigned jpct) {
    int i;

    cap_hi(c, jitu(275u, jpct, 30u)); /* header */
    cap_lo(c, jitu(10450u, jpct, 15u));
    cap_hi(c, jitu(275u, jpct, 30u)); /* sync */
    cap_lo(c, jitu(2750u, jpct, 15u));
    for(i = bits - 1; i >= 0; i--) {
        if((bits == 36) && (i == 8)) {
            /* dimm stroke */
            cap_hi(c, jitu(275u, jpct, 30u));
            cap_lo(c, jitu(275u, jpct, 15u));
            cap_hi(c, jitu(275u, jpct, 30u));
            cap_lo(c, jitu(275u, jpct, 15u));
        } else if(((key >> i) & 1u) != 0u) {
            cap_hi(c, jitu(275u, jpct, 30u));
            cap_lo(c, jitu(1375u, jpct, 15u));
            cap_hi(c, jitu(275u, jpct, 30u));
            cap_lo(c, jitu(275u, jpct, 15u));
        } else {
            cap_hi(c, jitu(275u, jpct, 30u));
            cap_lo(c, jitu(275u, jpct, 15u));
            cap_hi(c, jitu(275u, jpct, 30u));
            cap_lo(c, jitu(1375u, jpct, 15u));
        }
    }
}

static void it_frame(cap_t* c, unsigned long long key, int bits, unsigned jpct) {
    it_frame_n(c, key, bits, jpct);
}

/* Next frame's header HIGH + trailing idle LOW: terminates the last frame
 * exactly like a continuing burst, keeping element parity LOW-ending. */
static void it_trail(cap_t* c, unsigned jpct) {
    cap_hi(c, jitu(275u, jpct, 30u));
    cap_lo(c, jitu(14000u, jpct, 15u));
}

/* Doitrand frame: LOW 62*TE header, HIGH ~2*TE start bit, then bits
 * LOW-first: 1 = LOW long + HIGH TE, 0 = LOW TE + HIGH long.
 * The frame ends on the last bit's HIGH. */
static void doi_frame_n(cap_t* c, unsigned long long key, int nbits, unsigned jpct) {
    int i;

    cap_lo(c, jitu(24800u, jpct, 15u)); /* header */
    cap_hi(c, jitu(700u, jpct, 15u));   /* start bit (2*TE - 100) */
    for(i = 36; i >= 37 - nbits; i--) {
        if(((key >> i) & 1u) != 0u) {
            cap_lo(c, jitu(1100u, jpct, 15u));
            cap_hi(c, jitu(400u, jpct, 15u));
        } else {
            cap_lo(c, jitu(400u, jpct, 15u));
            cap_hi(c, jitu(1100u, jpct, 15u));
        }
    }
}

static void doi_frame(cap_t* c, unsigned long long key, unsigned jpct) {
    doi_frame_n(c, key, 37, jpct);
}

/* Elplast frame: 18 bits MSB-first starting at HIGH;
 * 1 = HIGH long + LOW TE, 0 = HIGH TE + LOW long;
 * the last bit's LOW is the inter-frame gap 8*long. */
static void elp_frame_n(cap_t* c, uint32_t key, int nbits, unsigned jpct) {
    int i;
    int last_i = 18 - nbits;

    for(i = 17; i >= last_i; i--) {
        int last = (i == last_i);
        if(((key >> i) & 1u) != 0u) {
            cap_hi(c, jitu(1550u, jpct, 10u));
            cap_lo(c, last ? jitu(12400u, jpct, 15u) : jitu(230u, jpct, 15u));
        } else {
            cap_hi(c, jitu(230u, jpct, 15u));
            cap_lo(c, last ? jitu(12400u, jpct, 15u) : jitu(1550u, jpct, 10u));
        }
    }
}

static void elp_frame(cap_t* c, uint32_t key, unsigned jpct) {
    elp_frame_n(c, key, 18, jpct);
}

/* Deterministic pseudo noise: alternating H/L in 150..850 us with occasional
 * long LOWs inside Elplast/ITv3 header windows so sync attempts fail. */
static void build_noise(cap_t* c, uint32_t seed) {
    uint32_t s = seed;
    int i;

    cap_reset(c);
    for(i = 0; i < 90; i++) {
        s = (s * 1664525u) + 1013904223u;
        cap_hi(c, 150u + (s % 700u));
        s = (s * 1664525u) + 1013904223u;
        if((s % 11u) == 0u) {
            cap_lo(c, 10000u + (s % 900u));
        } else {
            cap_lo(c, 150u + (s % 700u));
        }
    }
}

/* ------------------------------------------------------------------ */
/* Intertechno_V3                                                       */
/* ------------------------------------------------------------------ */

static void test_intertechno(void) {
    triada_proto_extra_t o;
    const unsigned long long k1 = 0x3F86C59Full;
    const unsigned long long k2 = 0x1A2B3C4Dull;
    const unsigned long long kd = 0x42D2E8856ull; /* 36-bit dimming sample */

    /* basic: 2 frames, LOW-first polarity with leading idle LOW */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    it_frame(&g_cap, k1, 32, 0u);
    it_frame(&g_cap, k1, 32, 0u);
    it_trail(&g_cap, 0u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("itv basic", &o, "Intertechno_V3", k1, 32u, 275u, 2u);

    /* 36-bit dimming frame decodes with 36 bits */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    it_frame(&g_cap, kd, 36, 0u);
    it_frame(&g_cap, kd, 36, 0u);
    it_trail(&g_cap, 0u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("itv dimm", &o, "Intertechno_V3", kd, 36u, 275u, 2u);

    /* repeats: 3 frames -> decoded frames 1 and 3, repeats > 1 */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    it_frame(&g_cap, k1, 32, 0u);
    it_frame(&g_cap, k1, 32, 0u);
    it_frame(&g_cap, k1, 32, 0u);
    it_trail(&g_cap, 0u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("itv repeat", &o, "Intertechno_V3", k1, 32u, 275u, 3u);

    /* polarity: list starts with a HIGH pulse, first_level = 1 */
    cap_reset(&g_cap);
    it_frame(&g_cap, k1, 32, 0u);
    it_frame(&g_cap, k1, 32, 0u);
    it_trail(&g_cap, 0u);
    CHECK(run_cap(&g_cap, 1u, &o));
    expect_match("itv flip", &o, "Intertechno_V3", k1, 32u, 275u, 2u);

    /* +15% timing jitter still decodes */
    g_jflip = 0u;
    cap_reset(&g_cap);
    cap_lo(&g_cap, jitu(14000u, 15u, 15u));
    it_frame(&g_cap, k1, 32, 15u);
    it_frame(&g_cap, k1, 32, 15u);
    it_trail(&g_cap, 15u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("itv jitter15", &o, "Intertechno_V3", k1, 32u, 275u, 2u);

    /* two different keys keep their own keys */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    it_frame(&g_cap, k1, 32, 0u);
    it_frame(&g_cap, k1, 32, 0u);
    it_trail(&g_cap, 0u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("itv key1", &o, "Intertechno_V3", k1, 32u, 275u, 2u);

    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    it_frame(&g_cap, k2, 32, 0u);
    it_frame(&g_cap, k2, 32, 0u);
    it_trail(&g_cap, 0u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("itv key2", &o, "Intertechno_V3", k2, 32u, 275u, 2u);

    /* wrong header gap (14000 instead of 10450) is rejected */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    cap_hi(&g_cap, 275u);
    cap_lo(&g_cap, 14000u); /* bad header gap (decoder wants 10175 +- 2250) */
    cap_hi(&g_cap, 275u);
    cap_lo(&g_cap, 2750u);
    {
        int i;
        for(i = 31; i >= 0; i--) {
            cap_hi(&g_cap, 275u);
            cap_lo(&g_cap, ((k1 >> i) & 1u) ? 1375u : 275u);
            cap_hi(&g_cap, 275u);
            cap_lo(&g_cap, ((k1 >> i) & 1u) ? 275u : 1375u);
        }
    }
    it_trail(&g_cap, 0u);
    expect_no_match("itv wronghdr", run_cap(&g_cap, 0u, &o), &o);

    /* truncated frame (cut inside the key bits) is rejected */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    it_frame(&g_cap, k1, 32, 0u);
    g_cap.n = 55u; /* idle + header + sync + ~12 bits */
    expect_no_match("itv trunc", run_cap(&g_cap, 0u, &o), &o);

    /* 20 bits < 32 minimum is rejected */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    it_frame_n(&g_cap, k1, 20, 0u);
    it_trail(&g_cap, 0u);
    expect_no_match("itv undermin", run_cap(&g_cap, 0u, &o), &o);
}

/* ------------------------------------------------------------------ */
/* Doitrand                                                             */
/* ------------------------------------------------------------------ */

static void test_doitrand(void) {
    triada_proto_extra_t o;
    const unsigned long long k1 = 0x0000082F5Full;
    const unsigned long long k2 = 0x0002082F5Full;

    /* basic: 2 frames; frame 1 is reported at frame 2's header gap,
     * frame 2 at the trailing idle LOW */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    cap_hi(&g_cap, 400u); /* tail HIGH of a previous word keeps parity */
    doi_frame(&g_cap, k1, 0u);
    doi_frame(&g_cap, k1, 0u);
    cap_lo(&g_cap, 14000u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("doi basic", &o, "Doitrand", k1, 37u, 400u, 2u);

    /* repeats: 3 frames -> repeats = 3 */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    cap_hi(&g_cap, 400u);
    doi_frame(&g_cap, k1, 0u);
    doi_frame(&g_cap, k1, 0u);
    doi_frame(&g_cap, k1, 0u);
    cap_lo(&g_cap, 14000u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("doi repeat", &o, "Doitrand", k1, 37u, 400u, 3u);

    /* polarity: first_level = 1, list starts with a HIGH pulse */
    cap_reset(&g_cap);
    doi_frame(&g_cap, k1, 0u);
    doi_frame(&g_cap, k1, 0u);
    cap_lo(&g_cap, 14000u);
    CHECK(run_cap(&g_cap, 1u, &o));
    expect_match("doi flip", &o, "Doitrand", k1, 37u, 400u, 2u);

    /* +15% timing jitter still decodes */
    g_jflip = 0u;
    cap_reset(&g_cap);
    cap_lo(&g_cap, jitu(14000u, 15u, 15u));
    cap_hi(&g_cap, jitu(400u, 15u, 15u));
    doi_frame(&g_cap, k1, 15u);
    doi_frame(&g_cap, k1, 15u);
    cap_lo(&g_cap, jitu(14000u, 15u, 15u));
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("doi jitter15", &o, "Doitrand", k1, 37u, 400u, 2u);

    /* two different keys keep their own keys */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    cap_hi(&g_cap, 400u);
    doi_frame(&g_cap, k1, 0u);
    doi_frame(&g_cap, k1, 0u);
    cap_lo(&g_cap, 14000u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("doi key1", &o, "Doitrand", k1, 37u, 400u, 2u);

    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    cap_hi(&g_cap, 400u);
    doi_frame(&g_cap, k2, 0u);
    doi_frame(&g_cap, k2, 0u);
    cap_lo(&g_cap, 14000u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("doi key2", &o, "Doitrand", k2, 37u, 400u, 2u);

    /* wrong header gap (20000 instead of 24800 +- 4500) on every frame */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    cap_hi(&g_cap, 400u);
    {
        int i;
        cap_lo(&g_cap, 20000u); /* bad header */
        cap_hi(&g_cap, 700u);
        for(i = 36; i >= 0; i--) {
            cap_lo(&g_cap, ((k1 >> i) & 1u) ? 1100u : 400u);
            cap_hi(&g_cap, ((k1 >> i) & 1u) ? 400u : 1100u);
        }
        cap_lo(&g_cap, 20000u); /* bad header on frame 2 as well */
        cap_hi(&g_cap, 700u);
        for(i = 36; i >= 0; i--) {
            cap_lo(&g_cap, ((k1 >> i) & 1u) ? 1100u : 400u);
            cap_hi(&g_cap, ((k1 >> i) & 1u) ? 400u : 1100u);
        }
    }
    cap_lo(&g_cap, 14000u);
    expect_no_match("doi wronghdr", run_cap(&g_cap, 0u, &o), &o);

    /* truncated frame is rejected */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    cap_hi(&g_cap, 400u);
    doi_frame(&g_cap, k1, 0u);
    g_cap.n = 24u; /* idle + tail + header + start + ~10 bits */
    expect_no_match("doi trunc", run_cap(&g_cap, 0u, &o), &o);

    /* 30 bits < 37 minimum is rejected */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 14000u);
    cap_hi(&g_cap, 400u);
    doi_frame_n(&g_cap, k1, 30, 0u);
    cap_lo(&g_cap, 14000u);
    expect_no_match("doi undermin", run_cap(&g_cap, 0u, &o), &o);
}

/* ------------------------------------------------------------------ */
/* Elplast                                                              */
/* ------------------------------------------------------------------ */

static void test_elplast(void) {
    triada_proto_extra_t o;
    const uint32_t k1 = 0x32C0Au;
    const uint32_t k2 = 0x32C82u;

    /* basic: idle gap + 2 frames; frame 1 decodes (frame 2 is skipped and
     * re-arms the gap window, but the capture ends before frame 3) */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 12400u);
    elp_frame(&g_cap, k1, 0u);
    elp_frame(&g_cap, k1, 0u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("elp basic", &o, "Elplast", k1, 18u, 230u, 1u);

    /* repeats: 4 frames -> decoded frames 1 and 3, repeats > 1 */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 12400u);
    elp_frame(&g_cap, k1, 0u);
    elp_frame(&g_cap, k1, 0u);
    elp_frame(&g_cap, k1, 0u);
    elp_frame(&g_cap, k1, 0u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("elp repeat", &o, "Elplast", k1, 18u, 230u, 2u);

    /* polarity: capture starts with the first bit's HIGH, first_level = 1 */
    cap_reset(&g_cap);
    elp_frame(&g_cap, k1, 0u);
    elp_frame(&g_cap, k1, 0u);
    elp_frame(&g_cap, k1, 0u);
    elp_frame(&g_cap, k1, 0u);
    CHECK(run_cap(&g_cap, 1u, &o));
    expect_match("elp flip", &o, "Elplast", k1, 18u, 230u, 2u);

    /* +10% timing jitter still decodes (te_long window is +-10.3%) */
    g_jflip = 0u;
    cap_reset(&g_cap);
    cap_lo(&g_cap, jitu(12400u, 10u, 15u));
    elp_frame(&g_cap, k1, 10u);
    elp_frame(&g_cap, k1, 10u);
    elp_frame(&g_cap, k1, 10u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("elp jitter10", &o, "Elplast", k1, 18u, 230u, 2u);

    /* two different keys keep their own keys */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 12400u);
    elp_frame(&g_cap, k1, 0u);
    elp_frame(&g_cap, k1, 0u);
    elp_frame(&g_cap, k1, 0u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("elp key1", &o, "Elplast", k1, 18u, 230u, 2u);

    cap_reset(&g_cap);
    cap_lo(&g_cap, 12400u);
    elp_frame(&g_cap, k2, 0u);
    elp_frame(&g_cap, k2, 0u);
    elp_frame(&g_cap, k2, 0u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("elp key2", &o, "Elplast", k2, 18u, 230u, 2u);

    /* wrong gap (10000 instead of 12400 +- 2080) is rejected */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 10000u); /* bad gap */
    {
        int i;
        for(i = 17; i >= 1; i--) {
            cap_hi(&g_cap, ((k1 >> i) & 1u) ? 1550u : 230u);
            cap_lo(&g_cap, ((k1 >> i) & 1u) ? 230u : 1550u);
        }
        cap_hi(&g_cap, ((k1 >> 0) & 1u) ? 1550u : 230u);
        cap_lo(&g_cap, 10000u); /* bad gap also ends the frame */
    }
    expect_no_match("elp wronggap", run_cap(&g_cap, 0u, &o), &o);

    /* truncated frame is rejected */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 12400u);
    elp_frame(&g_cap, k1, 0u);
    g_cap.n = 21u; /* idle gap + 10 bits */
    expect_no_match("elp trunc", run_cap(&g_cap, 0u, &o), &o);

    /* 16 bits + gap = 17 bits < 18 minimum is rejected */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 12400u);
    elp_frame_n(&g_cap, k1, 16, 0u);
    expect_no_match("elp undermin", run_cap(&g_cap, 0u, &o), &o);
}

/* ------------------------------------------------------------------ */
/* LinearDelta3                                                         */
/* ------------------------------------------------------------------ */

static void test_linear(void) {
    triada_proto_extra_t o;
    const uint32_t k1 = 0x83u; /* bit 0 = 1 -> 73*TE guard */
    const uint32_t k2 = 0x2Cu; /* bit 0 = 0 -> 70*TE guard */

    /* basic: header + 4 words; the reference decoder reports a word only on
     * the second identical decode, so the 4th word fires (repeats = 1) */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 35000u); /* header 70*TE */
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("lin basic", &o, "LinearDelta3", k1, 8u, 500u, 1u);

    /* repeats: 7 words -> decoded words 4 and 7, repeats > 1 */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 35000u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("lin repeat", &o, "LinearDelta3", k1, 8u, 500u, 2u);

    /* polarity: list starts with a HIGH pulse, first_level = 1 */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 35000u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    CHECK(run_cap(&g_cap, 1u, &o));
    expect_match("lin flip", &o, "LinearDelta3", k1, 8u, 500u, 1u);

    /* timing jitter still decodes (element caps keep reference windows) */
    g_jflip = 0u;
    cap_reset(&g_cap);
    cap_lo(&g_cap, jitu(35000u, 12u, 9u));
    lin_frame(&g_cap, k1, 12u);
    lin_frame(&g_cap, k1, 12u);
    lin_frame(&g_cap, k1, 12u);
    lin_frame(&g_cap, k1, 12u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("lin jitter", &o, "LinearDelta3", k1, 8u, 500u, 1u);

    /* two different keys keep their own keys */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 35000u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("lin key1", &o, "LinearDelta3", k1, 8u, 500u, 1u);

    cap_reset(&g_cap);
    cap_lo(&g_cap, 35000u);
    lin_frame(&g_cap, k2, 0u);
    lin_frame(&g_cap, k2, 0u);
    lin_frame(&g_cap, k2, 0u);
    lin_frame(&g_cap, k2, 0u);
    CHECK(run_cap(&g_cap, 0u, &o));
    expect_match("lin key2", &o, "LinearDelta3", k2, 8u, 500u, 1u);

    /* wrong header gap (31000, outside 35000 +- 3600) is rejected */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 31000u); /* bad header */
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    lin_frame(&g_cap, k1, 0u);
    expect_no_match("lin wronghdr", run_cap(&g_cap, 0u, &o), &o);

    /* truncated frame is rejected */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 35000u);
    lin_frame(&g_cap, k1, 0u);
    g_cap.n = 9u; /* header + 4 bits */
    expect_no_match("lin trunc", run_cap(&g_cap, 0u, &o), &o);

    /* 4 bits + gap = 5 bits < 8 minimum is rejected */
    cap_reset(&g_cap);
    cap_lo(&g_cap, 35000u);
    lin_frame_n(&g_cap, k1, 4, 0u);
    expect_no_match("lin undermin", run_cap(&g_cap, 0u, &o), &o);
}

/* ------------------------------------------------------------------ */
/* API safety and rejections                                            */
/* ------------------------------------------------------------------ */

static void test_safety(void) {
    triada_proto_extra_t o;
    uint16_t tiny[8] = {35000u, 500u, 3500u, 500u, 3500u, 500u, 3500u, 500u};

    memset(&o, 0xAA, sizeof(o));
    CHECK(!triada_proto_g4_analyze(NULL, 10u, 0u, &o));
    ck_u64("null data", "valid(cleared)", o.valid, 0u);
    ck_u64("null data", "protocol(cleared)", o.protocol[0], 0u);

    memset(&o, 0xAA, sizeof(o));
    CHECK(!triada_proto_g4_analyze(tiny, 0u, 0u, &o));
    ck_u64("count 0", "valid(cleared)", o.valid, 0u);
    ck_u64("count 0", "te_us(cleared)", o.te_us, 0u);

    CHECK(!triada_proto_g4_analyze(tiny, 8u, 0u, NULL)); /* must not crash */
    CHECK(!triada_proto_g4_analyze(NULL, 0u, 1u, NULL));

    memset(&o, 0xAA, sizeof(o));
    CHECK(!triada_proto_g4_analyze(tiny, 1u, 0u, &o));
    ck_u64("count 1", "valid(cleared)", o.valid, 0u);

    memset(&o, 0xAA, sizeof(o));
    CHECK(!triada_proto_g4_analyze(tiny, 2u, 0u, &o));
    ck_u64("count 2", "valid(cleared)", o.valid, 0u);

    memset(&o, 0xAA, sizeof(o));
    CHECK(!triada_proto_g4_analyze(tiny, 5u, 0u, &o));
    ck_u64("count 5", "valid(cleared)", o.valid, 0u);

    /* noise: never decodes as any protocol in the group */
    build_noise(&g_cap, 0x12345678u);
    expect_no_match("noise 1", run_cap(&g_cap, 0u, &o), &o);
    build_noise(&g_cap, 0xDEADBEEFu);
    expect_no_match("noise 2", run_cap(&g_cap, 1u, &o), &o);

    /* constant short pulses: no decoder may sync or reach min bits */
    cap_reset(&g_cap);
    {
        int i;
        for(i = 0; i < 40; i++) {
            cap_hi(&g_cap, 500u);
            cap_lo(&g_cap, 500u);
        }
    }
    expect_no_match("constant pulses", run_cap(&g_cap, 0u, &o), &o);
}

int main(void) {
    test_intertechno();
    test_doitrand();
    test_elplast();
    test_linear();
    test_safety();

    if(g_build_err != 0) {
        g_checks++;
        g_failed++;
        printf("FAIL capture builders produced %d alternation/overflow errors\n", g_build_err);
    }

    printf("triada_proto_g4 tests: %d checks, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
