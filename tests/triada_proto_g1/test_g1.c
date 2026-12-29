/* Host tests for the g1 protocol pack: Holtek, Holtek_HT12X, MegaCode,
 * Mastercode. Waveforms are synthesised from Momentum's encoder layouts. */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "triada_proto_extra.h"

static int g_checks = 0;
static int g_failed = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if(!(cond)) {                                                            \
            g_failed++;                                                          \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
        }                                                                        \
    } while(0)

#define MAXP 2048
typedef struct {
    uint16_t d[MAXP];
    uint8_t lv[MAXP];
    size_t n;
} wave_t;

static void w_reset(wave_t* w) {
    w->n = 0;
}

static void w_emit(wave_t* w, uint8_t level, uint32_t dur) {
    if(dur == 0u) return;
    if(w->n > 0 && w->lv[w->n - 1] == level) {
        uint32_t m = (uint32_t)w->d[w->n - 1] + dur;
        w->d[w->n - 1] = (uint16_t)((m > 65535u) ? 65535u : m);
        return;
    }
    if(w->n >= MAXP) return;
    w->d[w->n] = (uint16_t)((dur > 65535u) ? 65535u : dur);
    w->lv[w->n] = level;
    w->n++;
}

static void w_jitter(const wave_t* src, wave_t* dst) {
    memcpy(dst, src, sizeof(*dst));
    for(size_t i = 0; i < dst->n; i++) {
        uint32_t v = dst->d[i];
        v = (i & 1u) ? (v * 105u) / 100u : (v * 95u) / 100u;
        if(v == 0u) v = 1u;
        if(v > 65535u) v = 65535u;
        dst->d[i] = (uint16_t)v;
    }
}

static void w_noise(wave_t* w, size_t count, uint32_t seed) {
    w_reset(w);
    uint32_t s = seed;
    for(size_t i = 0; i < count; i++) {
        s = s * 1664525u + 1013904223u;
        uint32_t dur = 100u + ((s >> 16) % 2900u);
        w_emit(w, (uint8_t)(i & 1u), dur);
    }
}

static bool dec(const wave_t* w, size_t skip, triada_proto_extra_t* out) {
    uint8_t fl = (skip < w->n) ? w->lv[skip] : 0u;
    return triada_proto_g1_analyze(w->d + skip, w->n - skip, fl, out);
}

/* ---------------- synthesis (Momentum encoder layouts) ---------------- */

static void add_holtek(wave_t* w, uint64_t key, int reps) {
    for(int r = 0; r < reps; r++) {
        w_emit(w, 0, 36u * 430u);
        w_emit(w, 1, 430u);
        for(int i = 39; i >= 0; i--) {
            if((key >> i) & 1u) {
                w_emit(w, 0, 870u);
                w_emit(w, 1, 430u);
            } else {
                w_emit(w, 0, 430u);
                w_emit(w, 1, 870u);
            }
        }
    }
}

static void add_ht12x(wave_t* w, uint32_t key, int reps) {
    for(int r = 0; r < reps; r++) {
        w_emit(w, 0, 320u * 28u);
        w_emit(w, 1, 320u);
        for(int i = 11; i >= 0; i--) {
            if((key >> i) & 1u) {
                w_emit(w, 0, 640u);
                w_emit(w, 1, 320u);
            } else {
                w_emit(w, 0, 320u);
                w_emit(w, 1, 640u);
            }
        }
    }
}

static void add_megacode(wave_t* w, uint32_t data, int reps) {
    for(int r = 0; r < reps; r++) {
        w_emit(w, 0, ((data & 1u) ? 11u : 14u) * 1000u);
        w_emit(w, 1, 1000u);
        for(int i = 23; i >= 1; i--) {
            uint32_t bi = (data >> i) & 1u;
            uint32_t prev = (data >> (i - 1)) & 1u;
            uint32_t g;
            if(bi) {
                g = prev ? 5000u : 2000u;
            } else {
                g = prev ? 8000u : 5000u;
            }
            w_emit(w, 0, g);
            w_emit(w, 1, 1000u);
        }
    }
}

static void add_mastercode(wave_t* w, uint64_t key, int reps) {
    const uint32_t S = 1072u, L = 2145u;
    for(int r = 0; r < reps; r++) {
        if(r == 0) w_emit(w, 0, 15u * S);
        for(int i = 35; i >= 1; i--) {
            if((key >> i) & 1u) {
                w_emit(w, 1, L);
                w_emit(w, 0, S);
            } else {
                w_emit(w, 1, S);
                w_emit(w, 0, L);
            }
        }
        if(key & 1u) {
            w_emit(w, 1, L);
            w_emit(w, 0, S + 13u * S);
        } else {
            w_emit(w, 1, S);
            w_emit(w, 0, L + 13u * S);
        }
    }
}

/* ---------------- per-protocol test bodies ---------------- */

static void test_holtek(void) {
    const uint64_t keyA = 0x5A12345678ULL;
    const uint64_t keyB = 0x5F0F1E2D3CULL;
    wave_t w, wj;
    triada_proto_extra_t out;

    w_reset(&w);
    add_holtek(&w, keyA, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.valid);
    CHECK(strcmp(out.protocol, "Holtek") == 0);
    CHECK(out.key == keyA);
    CHECK(out.bit_count == 40);
    CHECK(out.te_us == 430);
    CHECK(out.repeats == 1);

    w_jitter(&w, &wj);
    CHECK(dec(&wj, 0, &out));
    CHECK(strcmp(out.protocol, "Holtek") == 0);
    CHECK(out.key == keyA);

    w_reset(&w);
    add_holtek(&w, keyA, 3);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyA);
    CHECK(out.repeats == 3);

    /* starts on a HIGH pulse: the first frame is lost, later ones decode */
    CHECK(dec(&w, 1, &out));
    CHECK(strcmp(out.protocol, "Holtek") == 0);
    CHECK(out.key == keyA);

    w_reset(&w);
    add_holtek(&w, keyB, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyB);
    CHECK(out.key != keyA);

    /* wrong header */
    w_reset(&w);
    w_emit(&w, 0, 4000u);
    w_emit(&w, 1, 430u);
    for(int i = 39; i >= 0; i--) {
        if((keyA >> i) & 1u) {
            w_emit(&w, 0, 870u);
            w_emit(&w, 1, 430u);
        } else {
            w_emit(&w, 0, 430u);
            w_emit(&w, 1, 870u);
        }
    }
    CHECK(!dec(&w, 0, &out));

    /* truncated (half the bits) */
    w_reset(&w);
    w_emit(&w, 0, 36u * 430u);
    w_emit(&w, 1, 430u);
    for(int i = 39; i >= 20; i--) {
        if((keyA >> i) & 1u) {
            w_emit(&w, 0, 870u);
            w_emit(&w, 1, 430u);
        } else {
            w_emit(&w, 0, 430u);
            w_emit(&w, 1, 870u);
        }
    }
    CHECK(!dec(&w, 0, &out));
}

static void test_ht12x(void) {
    const uint32_t keyA = 0xA5Cu;
    const uint32_t keyB = 0x3D2u;
    wave_t w, wj;
    triada_proto_extra_t out;

    w_reset(&w);
    add_ht12x(&w, keyA, 2);
    CHECK(dec(&w, 0, &out));
    CHECK(out.valid);
    CHECK(strcmp(out.protocol, "Holtek_HT12X") == 0);
    CHECK(out.key == keyA);
    CHECK(out.bit_count == 12);
    CHECK(out.repeats == 1);
    CHECK(out.te_us > 250 && out.te_us < 420);

    /* a single frame is not trusted (the reference needs two identical) */
    w_reset(&w);
    add_ht12x(&w, keyA, 1);
    CHECK(!dec(&w, 0, &out));

    w_reset(&w);
    add_ht12x(&w, keyA, 3);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyA);
    CHECK(out.repeats == 2);

    w_jitter(&w, &wj);
    CHECK(dec(&wj, 0, &out));
    CHECK(strcmp(out.protocol, "Holtek_HT12X") == 0);
    CHECK(out.key == keyA);

    /* skip the leading header LOW: starts on HIGH, second frame carries it */
    w_reset(&w);
    add_ht12x(&w, keyA, 4);
    CHECK(dec(&w, 1, &out));
    CHECK(strcmp(out.protocol, "Holtek_HT12X") == 0);
    CHECK(out.key == keyA);

    w_reset(&w);
    add_ht12x(&w, keyB, 2);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyB);
    CHECK(out.key != keyA);

    w_reset(&w);
    w_emit(&w, 0, 4000u);
    w_emit(&w, 1, 320u);
    for(int i = 11; i >= 0; i--) {
        if((keyA >> i) & 1u) {
            w_emit(&w, 0, 640u);
            w_emit(&w, 1, 320u);
        } else {
            w_emit(&w, 0, 320u);
            w_emit(&w, 1, 640u);
        }
    }
    CHECK(!dec(&w, 0, &out));

    w_reset(&w);
    w_emit(&w, 0, 320u * 28u);
    w_emit(&w, 1, 320u);
    for(int i = 11; i >= 6; i--) {
        if((keyA >> i) & 1u) {
            w_emit(&w, 0, 640u);
            w_emit(&w, 1, 320u);
        } else {
            w_emit(&w, 0, 320u);
            w_emit(&w, 1, 640u);
        }
    }
    CHECK(!dec(&w, 0, &out));
}

static void test_megacode(void) {
    const uint32_t keyA = 0x8F3A5Cu;
    const uint32_t keyB = 0xC0FFEEu;
    wave_t w, wj;
    triada_proto_extra_t out;

    w_reset(&w);
    add_megacode(&w, keyA, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.valid);
    CHECK(strcmp(out.protocol, "MegaCode") == 0);
    CHECK(out.key == keyA);
    CHECK(out.bit_count == 24);
    CHECK(out.te_us == 1000);
    CHECK(out.repeats == 1);

    w_jitter(&w, &wj);
    CHECK(dec(&wj, 0, &out));
    CHECK(strcmp(out.protocol, "MegaCode") == 0);
    CHECK(out.key == keyA);

    w_reset(&w);
    add_megacode(&w, keyA, 5);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyA);
    CHECK(out.repeats == 3);

    CHECK(dec(&w, 1, &out));
    CHECK(strcmp(out.protocol, "MegaCode") == 0);
    CHECK(out.key == keyA);

    w_reset(&w);
    add_megacode(&w, keyB, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyB);
    CHECK(out.key != keyA);

    /* wrong header (guard too short) */
    w_reset(&w);
    w_emit(&w, 0, 4000u);
    w_emit(&w, 1, 1000u);
    for(int i = 23; i >= 1; i--) {
        uint32_t bi = (keyA >> i) & 1u;
        uint32_t prev = (keyA >> (i - 1)) & 1u;
        uint32_t g = bi ? (prev ? 5000u : 2000u) : (prev ? 8000u : 5000u);
        w_emit(&w, 0, g);
        w_emit(&w, 1, 1000u);
    }
    CHECK(!dec(&w, 0, &out));

    /* truncated frame */
    w_reset(&w);
    w_emit(&w, 0, 11000u);
    w_emit(&w, 1, 1000u);
    for(int i = 23; i >= 12; i--) {
        uint32_t bi = (keyA >> i) & 1u;
        uint32_t prev = (keyA >> (i - 1)) & 1u;
        uint32_t g = bi ? (prev ? 5000u : 2000u) : (prev ? 8000u : 5000u);
        w_emit(&w, 0, g);
        w_emit(&w, 1, 1000u);
    }
    CHECK(!dec(&w, 0, &out));
}

static void test_mastercode(void) {
    const uint64_t keyA = 0x9A1B2C3D4ULL;
    const uint64_t keyB = 0x4D5E6F708ULL;
    wave_t w, wj;
    triada_proto_extra_t out;

    w_reset(&w);
    add_mastercode(&w, keyA, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.valid);
    CHECK(strcmp(out.protocol, "Mastercode") == 0);
    CHECK(out.key == keyA);
    CHECK(out.bit_count == 36);
    CHECK(out.te_us == 1072);
    CHECK(out.repeats == 1);

    w_jitter(&w, &wj);
    CHECK(dec(&wj, 0, &out));
    CHECK(strcmp(out.protocol, "Mastercode") == 0);
    CHECK(out.key == keyA);

    w_reset(&w);
    add_mastercode(&w, keyA, 3);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyA);
    CHECK(out.repeats == 3);

    CHECK(dec(&w, 1, &out));
    CHECK(strcmp(out.protocol, "Mastercode") == 0);
    CHECK(out.key == keyA);

    w_reset(&w);
    add_mastercode(&w, keyB, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyB);
    CHECK(out.key != keyA);

    /* wrong header: too short gap before the first frame */
    w_reset(&w);
    w_emit(&w, 0, 4000u);
    for(int i = 35; i >= 1; i--) {
        if((keyA >> i) & 1u) {
            w_emit(&w, 1, 2145u);
            w_emit(&w, 0, 1072u);
        } else {
            w_emit(&w, 1, 1072u);
            w_emit(&w, 0, 2145u);
        }
    }
    w_emit(&w, 1, 2145u);
    w_emit(&w, 0, 1072u + 13u * 1072u);
    CHECK(!dec(&w, 0, &out));

    /* truncated frame: 18 bits then plain gap */
    w_reset(&w);
    w_emit(&w, 0, 15u * 1072u);
    for(int i = 35; i >= 18; i--) {
        if((keyA >> i) & 1u) {
            w_emit(&w, 1, 2145u);
            w_emit(&w, 0, 1072u);
        } else {
            w_emit(&w, 1, 1072u);
            w_emit(&w, 0, 2145u);
        }
    }
    CHECK(!dec(&w, 0, &out));
}

static void test_rejects_and_api(void) {
    wave_t w;
    triada_proto_extra_t out;
    const uint16_t tiny[8] = {15000, 430, 870, 430, 870, 430, 870, 430};

    w_noise(&w, 400, 12345u);
    CHECK(!dec(&w, 0, &out));
    w_noise(&w, 400, 999u);
    CHECK(!dec(&w, 0, &out));

    CHECK(!triada_proto_g1_analyze(NULL, 10, 0, &out));
    CHECK(!triada_proto_g1_analyze(tiny, 0, 0, &out));
    CHECK(!triada_proto_g1_analyze(tiny, 1, 0, &out));
    CHECK(!triada_proto_g1_analyze(tiny, 5, 0, &out));
    CHECK(!triada_proto_g1_analyze(tiny, 8, 1, &out));
    CHECK(!triada_proto_g1_analyze(tiny, 8, 0, NULL));
    /* out is cleared on entry even when rejected */
    memset(&out, 0xAA, sizeof(out));
    CHECK(!triada_proto_g1_analyze(tiny, 3, 0, &out));
    CHECK(!out.valid);
    CHECK(out.protocol[0] == '\0');
}

int main(void) {
    test_holtek();
    test_ht12x();
    test_megacode();
    test_mastercode();
    test_rejects_and_api();
    printf("triada_proto_g1 tests: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
