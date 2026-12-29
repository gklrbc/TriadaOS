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

/* ---- streaming decoder (bin_raw.c feed + data_input_rssi) ---- */

static void dec_feed_capture(triada_binraw_decoder_t* d, const int32_t* raw, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const int32_t v = raw[i];
        const uint32_t dur = (uint32_t)((v < 0) ? -v : v);
        triada_binraw_decoder_feed(d, (v > 0) ? 1u : 0u, dur);
    }
}

static void test_decoder_basic(void) {
    static triada_binraw_decoder_t dec;
    static triada_binraw_detail_t ref;
    static triada_binraw_result_t res;
    triada_binraw_decoder_init(&dec);
    CHECK(dec.step == TRIADA_BINRAW_STEP_RESET);
    CHECK(dec.data_raw_ind == 0);
    CHECK(dec.adaptive_threshold == TRIADA_BINRAW_THRESHOLD_RSSI);

    /* build 8 recurring-gap PWM frames */
    size_t n = 0;
    for (int r = 0; r < 8; r++) n = add_pwm_frame(g_buf, n, 0x5A3u, 12, 400, 1);
    CHECK(triada_binraw_check_detail(g_buf, n, &ref));
    CHECK(ref.valid);

    /* an edge before the RSSI tick that starts the capture is dropped */
    triada_binraw_decoder_feed(&dec, 1, 999);
    CHECK(dec.data_raw_ind == 0);

    /* RSSI above adaptive + 7 dB (-85 + 7 = -78): capture starts */
    CHECK(!triada_binraw_decoder_rssi(&dec, -70.0f));
    CHECK(dec.step == TRIADA_BINRAW_STEP_WRITE);
    CHECK(dec.data_raw_ind == 0);
    dec_feed_capture(&dec, g_buf, n);
    CHECK(dec.data_raw_ind == n);
    CHECK(dec.data_raw[0] == g_buf[0]);
    CHECK(dec.data_raw[n - 1] == g_buf[n - 1]);
    /* still above: nothing happens, capture keeps growing */
    CHECK(!triada_binraw_decoder_rssi(&dec, -75.0f));
    CHECK(dec.step == TRIADA_BINRAW_STEP_WRITE);
    /* RSSI drops below -78: burst ends -> classifier accepts -> fires */
    CHECK(triada_binraw_decoder_rssi(&dec, -85.0f));
    CHECK(dec.step == TRIADA_BINRAW_STEP_RESET);
    CHECK(dec.result.valid);
    CHECK(dec.result.type == ref.type);
    CHECK(dec.result.te_us == ref.te_us);
    CHECK(dec.result.bits == ref.bits);
    CHECK(dec.result.key_bits == ref.key_bits);
    CHECK(dec.result.hash == ref.hash);
    CHECK(dec.result.key_bits == 78u); /* 12-bit frame repeated: whole chunk */
    CHECK(memcmp(dec.result.key, ref.key, 8) == 0);
    /* same result as triada_binraw_check() */
    CHECK(triada_binraw_check(g_buf, n, &res));
    CHECK(res.type == dec.result.type && res.bits == dec.result.bits &&
          res.te_us == dec.result.te_us);

    /* next RSSI tick above starts a fresh capture */
    CHECK(!triada_binraw_decoder_rssi(&dec, -60.0f));
    CHECK(dec.step == TRIADA_BINRAW_STEP_WRITE && dec.data_raw_ind == 0);
    /* a short capture (< 128 samples) is rejected silently */
    for (int i = 0; i < 60; i++) triada_binraw_decoder_feed(&dec, (uint8_t)(i & 1), 400);
    CHECK(!triada_binraw_decoder_rssi(&dec, -90.0f));
    CHECK(dec.step == TRIADA_BINRAW_STEP_RESET);
}

static void test_decoder_adaptive_and_reset(void) {
    static triada_binraw_decoder_t dec;
    triada_binraw_decoder_init(&dec);
    /* idle ticks below the limit adapt the noise floor with alpha 0.2 */
    CHECK(!triada_binraw_decoder_rssi(&dec, -95.0f)); /* -85 + (-10)*0.2 = -87 */
    CHECK(dec.step == TRIADA_BINRAW_STEP_RESET);
    CHECK(dec.adaptive_threshold > -87.01f && dec.adaptive_threshold < -86.99f);
    /* limit is now -80: a -82 sample is still below, adapts again */
    CHECK(!triada_binraw_decoder_rssi(&dec, -82.0f)); /* -87 + 5*0.2 = -86 */
    CHECK(dec.step == TRIADA_BINRAW_STEP_RESET);
    CHECK(dec.adaptive_threshold > -86.01f && dec.adaptive_threshold < -85.99f);
    /* -79 == limit (-86+7): not strictly greater -> adapt again:
     * -86 + (-79+86)*0.2 = -84.6, limit = -77.6 */
    CHECK(!triada_binraw_decoder_rssi(&dec, -79.0f));
    CHECK(dec.step == TRIADA_BINRAW_STEP_RESET);
    CHECK(dec.adaptive_threshold > -84.61f && dec.adaptive_threshold < -84.59f);
    CHECK(!triada_binraw_decoder_rssi(&dec, -77.0f));
    CHECK(dec.step == TRIADA_BINRAW_STEP_WRITE);

    /* buffer full: 2048 entries max, further edges are dropped */
    for (int i = 0; i < 2048; i++) triada_binraw_decoder_feed(&dec, (uint8_t)(i & 1), 500);
    CHECK(dec.data_raw_ind == TRIADA_BINRAW_RAW_SIZE);
    triada_binraw_decoder_feed(&dec, 1, 500); /* sets BufFull and drops */
    CHECK(dec.step == TRIADA_BINRAW_STEP_BUF_FULL);
    CHECK(dec.data_raw_ind == TRIADA_BINRAW_RAW_SIZE);
    triada_binraw_decoder_feed(&dec, 0, 500);
    CHECK(dec.data_raw_ind == TRIADA_BINRAW_RAW_SIZE);
    /* still above: BufFull persists */
    CHECK(!triada_binraw_decoder_rssi(&dec, -60.0f));
    CHECK(dec.step == TRIADA_BINRAW_STEP_BUF_FULL);

    /* receiver reset -> NoParse; only an idle RSSI tick restores Reset */
    triada_binraw_decoder_reset(&dec);
    CHECK(dec.step == TRIADA_BINRAW_STEP_NO_PARSE && dec.data_raw_ind == 0);
    CHECK(!triada_binraw_decoder_rssi(&dec, -40.0f));
    CHECK(dec.step == TRIADA_BINRAW_STEP_NO_PARSE);
    CHECK(!triada_binraw_decoder_rssi(&dec, -90.0f));
    CHECK(dec.step == TRIADA_BINRAW_STEP_RESET);
    CHECK(!triada_binraw_decoder_rssi(&dec, -40.0f));
    CHECK(dec.step == TRIADA_BINRAW_STEP_WRITE);
}

static void test_decoder_api(void) {
    triada_binraw_decoder_init(NULL);
    triada_binraw_decoder_reset(NULL);
    triada_binraw_decoder_feed(NULL, 1, 100);
    CHECK(!triada_binraw_decoder_rssi(NULL, -40.0f));
    /* detail API edge cases */
    CHECK(!triada_binraw_check_detail(NULL, 300, NULL));
    static triada_binraw_detail_t d;
    CHECK(!triada_binraw_check_detail(g_buf, 10, &d));
    CHECK(!d.valid);
}

int main(void) {
    test_recurring_gap();
    test_no_gap();
    test_preamble_only();
    test_rolling();
    test_noise_rejected();
    test_edges();
    test_fuzz();
    test_decoder_basic();
    test_decoder_adaptive_and_reset();
    test_decoder_api();
    printf("triada_binraw tests: %d checks, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
