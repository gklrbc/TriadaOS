/* Host tests for the Sub-GHz "Read RAW" recorder model (pure core, MSVC /std:c11).
 *
 * Covered:
 *   - init defaults (freq/preset/threshold, counters, flags, trace cleared)
 *   - append gating: ignored while stopped, saved flag, exact copy, resume
 *   - buffer fill: stop at MAX_SAMPLES, full+recording=false, partial appends
 *   - reset: clears samples/trace/flags, keeps freq/preset/threshold
 *   - start/stop/mark_saved/set_threshold
 *   - rssi_bar anchors (-105..-35 dBm linear, clamps, monotonic)
 *   - RSSI trace ring: below-threshold in-place overwrite, above-threshold
 *     advance, wrap after 100 points, mixtures, rssi_above, threshold change
 *   - NULL/zero-argument safety
 *   - fuzz: 20000 random ops against a shadow model, invariants checked
 */

#include "triada_rawrec.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Tiny test harness                                                    */
/* ------------------------------------------------------------------ */

static int g_checks = 0;
static int g_failed = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        g_checks++;                                                        \
        if (!(cond)) {                                                     \
            g_failed++;                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                  \
    } while (0)

#define CHECK_EQ_I(a, b)                                                   \
    do {                                                                   \
        long va_ = (long)(a);                                              \
        long vb_ = (long)(b);                                              \
        g_checks++;                                                        \
        if (va_ != vb_) {                                                  \
            g_failed++;                                                    \
            printf("FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__,        \
                   __LINE__, #a, #b, va_, vb_);                            \
        }                                                                  \
    } while (0)

/* Deterministic LCG so fuzz runs are reproducible. */
static uint32_t g_rng = 0x5EED1234u;

static uint32_t rng_next(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return g_rng;
}

/* Count array mismatches (returns number of wrong entries). */
static size_t diff_bytes(const uint8_t* a, const uint8_t* b, size_t n)
{
    size_t bad = 0;
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) {
            bad++;
        }
    }
    return bad;
}

/* ------------------------------------------------------------------ */
/* 1. init defaults                                                     */
/* ------------------------------------------------------------------ */

static void test_init_defaults(void)
{
    triada_rawrec_t rr;

    triada_rawrec_init(&rr, 433920000u, 1, -85); /* preset 1 = ook_650_async */

    CHECK_EQ_I(rr.freq_hz, 433920000);
    CHECK_EQ_I(rr.preset, 1);
    CHECK_EQ_I(rr.threshold_dbm, -85);
    CHECK_EQ_I(rr.count, 0);
    CHECK(rr.full == false);
    CHECK(rr.recording == false);
    CHECK(rr.saved == true);
    CHECK_EQ_I(rr.rssi_head, 0);
    CHECK(rr.rssi_wrapped == false);
    CHECK_EQ_I(rr.rssi_cur, 0);

    static uint8_t zeros[TRIADA_RAWREC_RSSI_POINTS];
    CHECK_EQ_I((long)diff_bytes(rr.rssi_hist, zeros, TRIADA_RAWREC_RSSI_POINTS), 0);

    CHECK_EQ_I(rr.samples[0], 0);
    CHECK_EQ_I(rr.samples[7], 0);
    CHECK_EQ_I(rr.samples[TRIADA_RAWREC_MAX_SAMPLES - 1], 0);

    /* Before any rssi() sample the last dBm is the floor: never "above". */
    CHECK(triada_rawrec_rssi_above(&rr) == false);
}

/* ------------------------------------------------------------------ */
/* 2. append gating + exact copy                                        */
/* ------------------------------------------------------------------ */

static void test_append_gating(void)
{
    triada_rawrec_t rr;
    uint16_t v3[3] = {11, 22, 33};
    uint16_t v2[2] = {44, 55};

    triada_rawrec_init(&rr, 868300000u, 0, -85);

    /* Not recording: append ignored, saved flag untouched. */
    CHECK(triada_rawrec_append(&rr, v3, 3) == false);
    CHECK_EQ_I(rr.count, 0);
    CHECK(rr.saved == true);
    CHECK(rr.recording == false);

    triada_rawrec_start(&rr);
    CHECK(rr.recording == true);
    CHECK(triada_rawrec_append(&rr, v3, 3) == true);
    CHECK_EQ_I(rr.count, 3);
    CHECK_EQ_I(rr.samples[0], 11);
    CHECK_EQ_I(rr.samples[1], 22);
    CHECK_EQ_I(rr.samples[2], 33);
    CHECK(rr.saved == false);
    CHECK(rr.recording == true);
    CHECK(rr.full == false);
    CHECK(triada_rawrec_is_full(&rr) == false);

    /* Stop: samples kept, further appends rejected. */
    triada_rawrec_stop(&rr);
    CHECK(rr.recording == false);
    CHECK(triada_rawrec_append(&rr, v2, 2) == false);
    CHECK_EQ_I(rr.count, 3);
    CHECK_EQ_I(rr.samples[0], 11);
    CHECK_EQ_I(rr.samples[2], 33);

    /* Restart resumes into the same buffer (caller resets explicitly). */
    triada_rawrec_start(&rr);
    CHECK(triada_rawrec_append(&rr, v2, 2) == true);
    CHECK_EQ_I(rr.count, 5);
    CHECK_EQ_I(rr.samples[3], 44);
    CHECK_EQ_I(rr.samples[4], 55);
}

/* ------------------------------------------------------------------ */
/* 3. buffer fill: exact stop at MAX, partial appends                    */
/* ------------------------------------------------------------------ */

static void test_buffer_fill(void)
{
    triada_rawrec_t rr;
    static uint16_t big[TRIADA_RAWREC_MAX_SAMPLES];
    static uint16_t tail[200];

    for (size_t i = 0; i < (size_t)TRIADA_RAWREC_MAX_SAMPLES; i++) {
        big[i] = (uint16_t)(i % 1000u);
    }
    for (size_t i = 0; i < sizeof(tail) / sizeof(tail[0]); i++) {
        tail[i] = (uint16_t)(5000u + i);
    }

    triada_rawrec_init(&rr, 315000000u, 0, -85);
    triada_rawrec_start(&rr);

    /* One shot exactly MAX: accepted, full, recording auto-stops. */
    CHECK(triada_rawrec_append(&rr, big, (size_t)TRIADA_RAWREC_MAX_SAMPLES) == true);
    CHECK_EQ_I(rr.count, TRIADA_RAWREC_MAX_SAMPLES);
    CHECK(rr.full == true);
    CHECK(triada_rawrec_is_full(&rr) == true);
    CHECK(rr.recording == false);
    CHECK_EQ_I(rr.samples[0], 0);
    CHECK_EQ_I(rr.samples[999], 999);
    CHECK_EQ_I(rr.samples[TRIADA_RAWREC_MAX_SAMPLES - 1], 4095 % 1000);
    CHECK(rr.saved == false);

    /* Anything after full: rejected, state frozen. */
    CHECK(triada_rawrec_append(&rr, big, 1) == false);
    CHECK_EQ_I(rr.count, TRIADA_RAWREC_MAX_SAMPLES);
    CHECK(rr.full == true);

    /* Even an explicit start() must not unblock a full buffer. */
    triada_rawrec_start(&rr);
    CHECK(triada_rawrec_append(&rr, big, 1) == false);
    CHECK_EQ_I(rr.count, TRIADA_RAWREC_MAX_SAMPLES);
    CHECK(rr.recording == true); /* start took effect, append still blocked */
    CHECK(rr.full == true);

    /* Partial append when fewer slots remain than requested. */
    triada_rawrec_init(&rr, 315000000u, 0, -85);
    triada_rawrec_start(&rr);
    CHECK(triada_rawrec_append(&rr, big, 4000) == true);
    CHECK_EQ_I(rr.count, 4000);
    CHECK(rr.full == false);
    CHECK(triada_rawrec_append(&rr, tail, 200) == true); /* only 96 fit */
    CHECK_EQ_I(rr.count, TRIADA_RAWREC_MAX_SAMPLES);
    CHECK(rr.full == true);
    CHECK(rr.recording == false);
    CHECK_EQ_I(rr.samples[3999], 999); /* first chunk intact */
    CHECK_EQ_I(rr.samples[4095], 5000 + 95); /* last 96 came from tail[] */
    CHECK(triada_rawrec_append(&rr, tail, 1) == false);
    CHECK_EQ_I(rr.count, TRIADA_RAWREC_MAX_SAMPLES);
}

/* ------------------------------------------------------------------ */
/* 4. reset                                                              */
/* ------------------------------------------------------------------ */

static void test_reset(void)
{
    triada_rawrec_t rr;
    uint16_t v[4] = {7, 8, 9, 10};
    /* One zeroed byte per byte of samples[] and rssi_hist[]. */
    static uint8_t zeros_samples[sizeof(((triada_rawrec_t*)0)->samples)];
    static uint8_t zeros_hist[sizeof(((triada_rawrec_t*)0)->rssi_hist)];

    triada_rawrec_init(&rr, 433920000u, 1, -85);
    triada_rawrec_start(&rr);
    CHECK(triada_rawrec_append(&rr, v, 4) == true);
    triada_rawrec_rssi(&rr, -50);
    triada_rawrec_rssi(&rr, -40);
    CHECK(rr.rssi_wrapped == false);
    CHECK_EQ_I(rr.rssi_head, 2);

    triada_rawrec_reset(&rr);

    CHECK_EQ_I(rr.count, 0);
    CHECK(rr.full == false);
    CHECK(rr.recording == false);
    CHECK(rr.saved == true);
    CHECK_EQ_I(rr.rssi_head, 0);
    CHECK(rr.rssi_wrapped == false);
    CHECK_EQ_I(rr.rssi_cur, 0);
    CHECK(triada_rawrec_rssi_above(&rr) == false);

    CHECK_EQ_I((long)diff_bytes(rr.rssi_hist, zeros_hist, TRIADA_RAWREC_RSSI_POINTS), 0);
    CHECK_EQ_I((long)diff_bytes((const uint8_t*)rr.samples, zeros_samples,
                                sizeof(rr.samples)), 0);

    /* Kept across reset: */
    CHECK_EQ_I(rr.freq_hz, 433920000);
    CHECK_EQ_I(rr.preset, 1);
    CHECK_EQ_I(rr.threshold_dbm, -85);
}

/* ------------------------------------------------------------------ */
/* 5. start/stop/mark_saved/set_threshold                               */
/* ------------------------------------------------------------------ */

static void test_lifecycle(void)
{
    triada_rawrec_t rr;
    uint16_t v[2] = {1, 2};

    triada_rawrec_init(&rr, 915000000u, 0, -85);

    triada_rawrec_mark_saved(&rr);
    CHECK(rr.saved == true);

    triada_rawrec_start(&rr);
    CHECK(triada_rawrec_append(&rr, v, 2) == true);
    CHECK(rr.saved == false);
    triada_rawrec_mark_saved(&rr);
    CHECK(rr.saved == true);

    triada_rawrec_set_threshold(&rr, -60);
    CHECK_EQ_I(rr.threshold_dbm, -60);

    CHECK(rr.recording == true);
    triada_rawrec_stop(&rr);
    CHECK(rr.recording == false);
    CHECK_EQ_I(rr.count, 2); /* samples kept through stop */
    CHECK_EQ_I(rr.freq_hz, 915000000); /* untouched */
}

/* ------------------------------------------------------------------ */
/* 6. rssi_bar anchors + monotonicity                                    */
/* ------------------------------------------------------------------ */

static void test_rssi_bar(void)
{
    CHECK_EQ_I(triada_rawrec_rssi_bar(-105), 0);
    CHECK_EQ_I(triada_rawrec_rssi_bar(-35), 100);
    CHECK_EQ_I(triada_rawrec_rssi_bar(-70), 50);
    /* Clamps: */
    CHECK_EQ_I(triada_rawrec_rssi_bar(-120), 0);
    CHECK_EQ_I(triada_rawrec_rssi_bar(-106), 0);
    CHECK_EQ_I(triada_rawrec_rssi_bar((int8_t)-128), 0);
    CHECK_EQ_I(triada_rawrec_rssi_bar(-34), 100);
    CHECK_EQ_I(triada_rawrec_rssi_bar(-10), 100);
    CHECK_EQ_I(triada_rawrec_rssi_bar((int8_t)127), 100);

    /* Monotonic non-decreasing over the whole int8 domain, always 0..100. */
    int bad = 0;
    int prev = triada_rawrec_rssi_bar((int8_t)-128);
    if (prev != 0) {
        bad++;
    }
    for (int d = -127; d <= 127; d++) {
        int b = triada_rawrec_rssi_bar((int8_t)d);
        if (b < prev || b < 0 || b > 100) {
            bad++;
        }
        prev = b;
    }
    if (prev != 100) {
        bad++;
    }
    CHECK_EQ_I(bad, 0);
}

/* ------------------------------------------------------------------ */
/* 7. RSSI trace ring                                                    */
/* ------------------------------------------------------------------ */

static void test_rssi_trace(void)
{
    triada_rawrec_t rr;
    static uint8_t expected[TRIADA_RAWREC_RSSI_POINTS];

    /* Below threshold: write in place, never advance. */
    triada_rawrec_init(&rr, 433920000u, 0, -85);
    triada_rawrec_rssi(&rr, -90);
    CHECK_EQ_I(rr.rssi_hist[0], triada_rawrec_rssi_bar(-90));
    CHECK_EQ_I(rr.rssi_head, 0);
    CHECK_EQ_I(rr.rssi_cur, triada_rawrec_rssi_bar(-90));
    CHECK_EQ_I(rr.rssi_dbm, -90);
    CHECK(triada_rawrec_rssi_above(&rr) == false);
    triada_rawrec_rssi(&rr, -100);
    CHECK_EQ_I(rr.rssi_hist[0], triada_rawrec_rssi_bar(-100)); /* overwritten */
    CHECK_EQ_I(rr.rssi_head, 0);
    CHECK(rr.rssi_wrapped == false);

    /* At threshold counts as "above"; above threshold advances. */
    triada_rawrec_rssi(&rr, -85);
    CHECK_EQ_I(rr.rssi_hist[0], triada_rawrec_rssi_bar(-85));
    CHECK_EQ_I(rr.rssi_head, 1);
    CHECK(triada_rawrec_rssi_above(&rr) == true);
    triada_rawrec_rssi(&rr, -50);
    CHECK_EQ_I(rr.rssi_hist[1], triada_rawrec_rssi_bar(-50));
    CHECK_EQ_I(rr.rssi_head, 2);
    CHECK(triada_rawrec_rssi_above(&rr) == true);

    /* Mixture: below writes the current slot in place, then above overwrites
     * that same slot and advances. */
    triada_rawrec_reset(&rr);
    triada_rawrec_rssi(&rr, -80); /* above */
    CHECK_EQ_I(rr.rssi_head, 1);
    triada_rawrec_rssi(&rr, -95); /* below: slot 1 in place */
    CHECK_EQ_I(rr.rssi_head, 1);
    CHECK_EQ_I(rr.rssi_hist[1], triada_rawrec_rssi_bar(-95));
    triada_rawrec_rssi(&rr, -70); /* above: slot 1 overwritten, advance */
    CHECK_EQ_I(rr.rssi_hist[1], triada_rawrec_rssi_bar(-70));
    CHECK_EQ_I(rr.rssi_head, 2);
    CHECK_EQ_I(rr.rssi_hist[2], 0); /* next slot untouched */
    CHECK(rr.rssi_wrapped == false);

    /* Threshold change affects the next rssi() call. */
    triada_rawrec_set_threshold(&rr, -60);
    triada_rawrec_rssi(&rr, -70); /* was above (-85), now below (-60) */
    CHECK(triada_rawrec_rssi_above(&rr) == false);
    CHECK_EQ_I(rr.rssi_head, 2); /* held */
    CHECK_EQ_I(rr.rssi_hist[2], triada_rawrec_rssi_bar(-70));
    triada_rawrec_rssi(&rr, -60); /* exactly at the new threshold */
    CHECK(triada_rawrec_rssi_above(&rr) == true);
    CHECK_EQ_I(rr.rssi_head, 3);
    triada_rawrec_rssi(&rr, -59);
    CHECK_EQ_I(rr.rssi_head, 4);

    /* Full lap: 100 above-threshold points -> wrapped, head back to 0. */
    triada_rawrec_init(&rr, 433920000u, 0, -128); /* everything is "above" */
    for (int i = 0; i < TRIADA_RAWREC_RSSI_POINTS; i++) {
        expected[i] = triada_rawrec_rssi_bar((int8_t)(-104 + i));
    }
    for (int i = 0; i < TRIADA_RAWREC_RSSI_POINTS; i++) {
        triada_rawrec_rssi(&rr, (int8_t)(-104 + i));
    }
    CHECK_EQ_I(rr.rssi_head, 0);
    CHECK(rr.rssi_wrapped == true);
    CHECK_EQ_I((long)diff_bytes(rr.rssi_hist, expected, TRIADA_RAWREC_RSSI_POINTS), 0);

    /* Lap+1 wraps around and overwrites slot 0 again. */
    triada_rawrec_rssi(&rr, -40);
    CHECK_EQ_I(rr.rssi_head, 1);
    CHECK_EQ_I(rr.rssi_hist[0], triada_rawrec_rssi_bar(-40));
    CHECK_EQ_I(rr.rssi_hist[1], expected[1]); /* untouched by this call */
    CHECK(rr.rssi_wrapped == true);
}

/* ------------------------------------------------------------------ */
/* 8. NULL / zero arguments                                              */
/* ------------------------------------------------------------------ */

static void test_null_args(void)
{
    triada_rawrec_t rr;
    uint16_t v[4] = {1, 2, 3, 4};

    /* Operations on NULL must not crash. */
    triada_rawrec_init(NULL, 433920000u, 0, -85);
    triada_rawrec_reset(NULL);
    triada_rawrec_start(NULL);
    triada_rawrec_stop(NULL);
    triada_rawrec_mark_saved(NULL);
    triada_rawrec_set_threshold(NULL, -60);
    triada_rawrec_rssi(NULL, -50);
    CHECK(triada_rawrec_is_full(NULL) == false);
    CHECK(triada_rawrec_rssi_above(NULL) == false);
    CHECK(triada_rawrec_append(NULL, v, 4) == false);

    /* Zero/NULL payload arguments. */
    triada_rawrec_init(&rr, 433920000u, 0, -85);
    triada_rawrec_start(&rr);
    CHECK(triada_rawrec_append(&rr, NULL, 4) == false);
    CHECK(triada_rawrec_append(&rr, v, 0) == false);
    CHECK_EQ_I(rr.count, 0);
    CHECK_EQ_I(rr.samples[0], 0);
    CHECK(rr.saved == true); /* nothing appended -> still no unsaved data */
}

/* ------------------------------------------------------------------ */
/* 9. fuzz: 20000 random ops vs shadow model                             */
/* ------------------------------------------------------------------ */

static void test_fuzz(void)
{
    triada_rawrec_t rr;
    uint16_t fbuf[600];
    size_t fz_scalar_bad = 0;
    size_t fz_hist_bad = 0;
    size_t fz_ret_bad = 0;
    size_t fz_range_bad = 0;
    int8_t last_dbm = -105;

    /* Shadow model mirroring the documented semantics. */
    size_t sh_count = 0;
    bool sh_full = false;
    bool sh_recording = false;
    bool sh_saved = true;
    uint8_t sh_head = 0;
    bool sh_wrapped = false;
    uint8_t sh_hist[TRIADA_RAWREC_RSSI_POINTS];
    uint8_t sh_cur = 0;
    int8_t sh_threshold = -85;

    memset(sh_hist, 0, sizeof(sh_hist));
    triada_rawrec_init(&rr, 433920000u, 0, sh_threshold);

    for (int op_i = 0; op_i < 20000; op_i++) {
        uint32_t op = rng_next() % 7u;

        if (op == 0) {
            uint32_t freq = rng_next();
            uint8_t preset = (uint8_t)(rng_next() % 4u);
            int t = (int)(rng_next() % 129u) - 128; /* -128..0 */
            sh_threshold = (int8_t)t;
            triada_rawrec_init(&rr, freq, preset, sh_threshold);
            sh_count = 0;
            sh_full = false;
            sh_recording = false;
            sh_saved = true;
            sh_head = 0;
            sh_wrapped = false;
            sh_cur = 0;
            memset(sh_hist, 0, sizeof(sh_hist));
            last_dbm = -105;
        } else if (op == 1) {
            triada_rawrec_reset(&rr);
            sh_count = 0;
            sh_full = false;
            sh_recording = false;
            sh_saved = true;
            sh_head = 0;
            sh_wrapped = false;
            sh_cur = 0;
            memset(sh_hist, 0, sizeof(sh_hist));
            last_dbm = -105;
        } else if (op == 2) {
            triada_rawrec_start(&rr);
            sh_recording = true;
        } else if (op == 3) {
            triada_rawrec_stop(&rr);
            sh_recording = false;
        } else if (op == 4) {
            size_t n = (size_t)(rng_next() % 600u) + 1u;
            bool expect;
            for (size_t i = 0; i < n; i++) {
                fbuf[i] = (uint16_t)(rng_next() % 100000u);
            }
            expect = sh_recording && !sh_full;
            if (expect) {
                size_t room = (size_t)TRIADA_RAWREC_MAX_SAMPLES - sh_count;
                size_t take = (n < room) ? n : room;
                sh_count += take;
                sh_saved = false;
                if (sh_count >= (size_t)TRIADA_RAWREC_MAX_SAMPLES) {
                    sh_count = (size_t)TRIADA_RAWREC_MAX_SAMPLES;
                    sh_full = true;
                    sh_recording = false;
                }
            }
            if (triada_rawrec_append(&rr, fbuf, n) != expect) {
                fz_ret_bad++;
            }
        } else if (op == 5) {
            int d = (int)(rng_next() % 256u) - 128; /* -128..127 */
            triada_rawrec_rssi(&rr, (int8_t)d);
            sh_cur = triada_rawrec_rssi_bar((int8_t)d);
            if (d >= (int)sh_threshold) {
                sh_hist[sh_head] = sh_cur;
                sh_head = (uint8_t)((sh_head + 1u) % (unsigned)TRIADA_RAWREC_RSSI_POINTS);
                if (sh_head == 0) {
                    sh_wrapped = true;
                }
            } else {
                sh_hist[sh_head] = sh_cur;
            }
            last_dbm = (int8_t)d;
        } else {
            int t = (int)(rng_next() % 129u) - 128; /* -128..0 */
            sh_threshold = (int8_t)t;
            triada_rawrec_set_threshold(&rr, sh_threshold);
        }

        /* Invariants + shadow agreement after every operation. */
        if (rr.count != sh_count) fz_scalar_bad++;
        if (rr.full != sh_full) fz_scalar_bad++;
        if (rr.recording != sh_recording) fz_scalar_bad++;
        if (rr.saved != sh_saved) fz_scalar_bad++;
        if (rr.rssi_head != sh_head) fz_scalar_bad++;
        if (rr.rssi_wrapped != sh_wrapped) fz_scalar_bad++;
        if (rr.rssi_cur != sh_cur) fz_scalar_bad++;
        if (rr.threshold_dbm != sh_threshold) fz_scalar_bad++;
        if (rr.rssi_head >= TRIADA_RAWREC_RSSI_POINTS) fz_range_bad++;
        if (rr.count > (size_t)TRIADA_RAWREC_MAX_SAMPLES) fz_range_bad++;
        if (rr.full != (rr.count == (size_t)TRIADA_RAWREC_MAX_SAMPLES)) fz_range_bad++;
        if (rr.rssi_cur > 100u) fz_range_bad++;
        if (triada_rawrec_rssi_above(&rr) != (last_dbm >= (int)sh_threshold)) fz_ret_bad++;

        fz_hist_bad += diff_bytes(rr.rssi_hist, sh_hist, TRIADA_RAWREC_RSSI_POINTS);
        for (size_t i = 0; i < TRIADA_RAWREC_RSSI_POINTS; i++) {
            if (rr.rssi_hist[i] > 100u) fz_range_bad++;
        }
    }

    CHECK_EQ_I((long)fz_scalar_bad, 0);
    CHECK_EQ_I((long)fz_hist_bad, 0);
    CHECK_EQ_I((long)fz_ret_bad, 0);
    CHECK_EQ_I((long)fz_range_bad, 0);
}

/* ------------------------------------------------------------------ */

int main(void)
{
    test_init_defaults();
    test_append_gating();
    test_buffer_fill();
    test_reset();
    test_lifecycle();
    test_rssi_bar();
    test_rssi_trace();
    test_null_args();
    test_fuzz();

    printf("triada_rawrec tests: %d checks, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
