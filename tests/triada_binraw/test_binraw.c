/* test_binraw.c - host tests for the Bin RAW validator (MSVC, pure C11). */
#include "triada_binraw.h"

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

#define MAX_SAMPLES 4096
static int32_t g_buf[MAX_SAMPLES];

static uint32_t g_rng = 0x1234567u;
static uint32_t rnd(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

/* Append one PWM frame (MSB first): bit 1 = HIGH 3T + LOW 1T, bit 0 = HIGH 1T + LOW 3T. */
static size_t add_pwm_frame(int32_t* out, size_t at, uint32_t bits, int nbits, int32_t te,
                            int add_gap) {
    for (int i = nbits - 1; i >= 0; i--) {
        int one = (int)((bits >> (unsigned)i) & 1u);
        out[at++] = one ? 3 * te : te;
        out[at++] = one ? te : 3 * te;
    }
    if (add_gap) {
        out[at++] = -30 * te;
    }
    return at;
}

static void test_recurring_gap(void) {
    size_t n = 0;
    for (int r = 0; r < 8; r++) {
        n = add_pwm_frame(g_buf, n, 0x5A3u, 12, 400, 1);
    }
    triada_binraw_result_t res;
    memset(&res, 0xAA, sizeof(res));
    bool ok = triada_binraw_check(g_buf, n, &res);
    printf("recurring: n=%u ok=%d type=%s te=%lu bits=%u\n", (unsigned)n, (int)ok,
           triada_binraw_type_name(res.type), (unsigned long)res.te_us, (unsigned)res.bits);
    CHECK(ok);
    CHECK(res.valid);
    CHECK(res.type == TRIADA_BINRAW_TYPE_GAP_RECURRING);
    CHECK(res.te_us >= 360u && res.te_us <= 440u);
    CHECK(res.bits == 78u); /* 12-bit frame + 30*TE gap folded in (reference count) */
    CHECK(strcmp(triada_binraw_type_name(TRIADA_BINRAW_TYPE_GAP_RECURRING), "GapRecurring") == 0);
}

static void test_no_gap(void) {
    size_t n = 0;
    for (int r = 0; r < 8; r++) {
        n = add_pwm_frame(g_buf, n, 0xA5Cu, 12, 400, 0);
    }
    /* 8 * 24 = 192 samples, no gaps -> NoGap */
    triada_binraw_result_t res;
    bool ok = triada_binraw_check(g_buf, n, &res);
    printf("no_gap: n=%u ok=%d type=%s te=%lu bits=%u\n", (unsigned)n, (int)ok,
           triada_binraw_type_name(res.type), (unsigned long)res.te_us, (unsigned)res.bits);
    CHECK(ok);
    CHECK(res.type == TRIADA_BINRAW_TYPE_NO_GAP);
    CHECK(res.te_us >= 360u && res.te_us <= 440u);
    CHECK(res.bits > 0u);
}

static void test_preamble_only(void) {
    size_t n = 0;
    for (int i = 0; i < 150; i++) {
        g_buf[n++] = (i & 1) ? -500 : 500;
    }
    triada_binraw_result_t res;
    bool ok = triada_binraw_check(g_buf, n, &res);
    printf("preamble: n=%u ok=%d type=%s te=%lu bits=%u\n", (unsigned)n, (int)ok,
           triada_binraw_type_name(res.type), (unsigned long)res.te_us, (unsigned)res.bits);
    CHECK(ok);
    CHECK(res.type == TRIADA_BINRAW_TYPE_NO_GAP);
    CHECK(res.te_us == 500u);
    CHECK(res.bits == (uint16_t)n);
}

static void test_rolling(void) {
    /* Frames A, B, A, B...: markup pattern [A,B,A,B...] gives recurring too if the
     * adjacent frames differ; use A,B,C,A,B,C to exercise the "every N packets" path. */
    size_t n = 0;
    const uint32_t words[3] = {0x111u, 0x222u, 0x333u};
    for (int r = 0; r < 9; r++) {
        n = add_pwm_frame(g_buf, n, words[r % 3], 12, 400, 1);
    }
    triada_binraw_result_t res;
    bool ok = triada_binraw_check(g_buf, n, &res);
    printf("rolling: n=%u ok=%d type=%s te=%lu bits=%u\n", (unsigned)n, (int)ok,
           triada_binraw_type_name(res.type), (unsigned long)res.te_us, (unsigned)res.bits);
    /* Whether the reference classifies this as rolling or recurring depends on
     * the adjacent-chunk comparison rules; pin whichever the reference gives,
     * it must at least be accepted as a gap-based capture. */
    CHECK(ok);
    CHECK(res.type == TRIADA_BINRAW_TYPE_GAP_ROLLING ||
          res.type == TRIADA_BINRAW_TYPE_GAP_RECURRING || res.type == TRIADA_BINRAW_TYPE_GAP_UNKNOWN);
    CHECK(res.te_us >= 360u && res.te_us <= 440u);
}

static void test_noise_rejected(void) {
    /* The reference classifier is permissive for tiny NoGap captures (it can
     * report 1..3 "bits" from a noise burst that starts with one TE-sized
     * interval). The app additionally requires bits >= 8, so noise must never
     * survive that gate. */
    int accepted = 0;
    int gap_like = 0;
    for (int t = 0; t < 200; t++) {
        size_t n = 200u + (rnd() % 600u);
        for (size_t i = 0; i < n; i++) {
            uint32_t sign = (i & 1u) ? 0x80000000u : 0u; /* alternate high/low */
            uint32_t dur = 60u + (rnd() % 2400u);
            g_buf[i] = (int32_t)(sign | dur);
        }
        triada_binraw_result_t res;
        bool ok = triada_binraw_check(g_buf, n, &res);
        if (ok) {
            accepted++;
            /* Like the reference, uniform noise can pass as a tiny/garbage
             * NoGap ("preamble") capture; the receiver only lists gap-framed
             * repeated signals (GAP_RECURRING / GAP_ROLLING / GAP_UNKNOWN),
             * so noise must never be classified as one of those. */
            if (res.type != TRIADA_BINRAW_TYPE_NO_GAP) gap_like++;
        }
    }
    printf("noise: accepted %d / 200 as NoGap, gap-framed: %d\n", accepted, gap_like);
    CHECK(gap_like == 0);
}

static void test_edges(void) {
    triada_binraw_result_t res;
    CHECK(!triada_binraw_check(NULL, 300, &res));
    CHECK(!triada_binraw_check(g_buf, 0, &res));
    for (size_t i = 0; i < 400; i++) g_buf[i] = (i & 1) ? -400 : 1200;
    CHECK(!triada_binraw_check(g_buf, 100, &res));
    CHECK(!triada_binraw_check(g_buf, 101, &res));
    /* out == NULL must still work */
    size_t n = 0;
    for (int r = 0; r < 8; r++) n = add_pwm_frame(g_buf, n, 0x5A3u, 12, 400, 1);
    CHECK(triada_binraw_check(g_buf, n, NULL));
    /* > 2048 samples: only the first 2048 are used, no OOB */
    for (size_t i = 0; i < 2048; i++) g_buf[i] = (i & 1) ? -400 : 1200;
    for (size_t i = 2048; i < MAX_SAMPLES; i++) g_buf[i] = 7;
    CHECK(triada_binraw_check(g_buf, MAX_SAMPLES, &res));
    CHECK(res.type == TRIADA_BINRAW_TYPE_NO_GAP);
}

static void test_fuzz(void) {
    for (int t = 0; t < 20000; t++) {
        size_t n = rnd() % 2049u;
        for (size_t i = 0; i < n; i++) {
            uint32_t dur = 1u + (rnd() % 65000u);
            g_buf[i] = (rnd() & 1u) ? (int32_t)dur : -(int32_t)dur;
        }
        triada_binraw_result_t res;
        (void)triada_binraw_check(g_buf, n, &res);
    }
    CHECK(1);
    /* sanity: type names are non-NULL for every enum value */
    for (int t = 0; t <= (int)TRIADA_BINRAW_TYPE_GAP_UNKNOWN; t++) {
        CHECK(triada_binraw_type_name((triada_binraw_type_t)t) != NULL);
    }
}

int main(void) {
    test_recurring_gap();
    test_no_gap();
    test_preamble_only();
    test_rolling();
    test_noise_rejected();
    test_edges();
    test_fuzz();
    printf("triada_binraw tests: %d checks, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
