/* Host tests for the Momentum Sub-GHz RX mechanics (MSVC, pure C11):
 * subghz_worker edge filter, subghz_threshold_rssi state machine and the
 * streaming static protocol decoders (GateTX, Nice FLO, CAME, Princeton,
 * Linear). */

#include "triada_proto_static.h"
#include "triada_sg_worker.h"

#include <stdio.h>
#include <string.h>

static int g_checks = 0;
static int g_failed = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        g_checks++;                                                       \
        if(!(cond)) {                                                     \
            g_failed++;                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                 \
    } while(0)

/* ------------------------------------------------------------------ */
/* worker filter                                                      */
/* ------------------------------------------------------------------ */

static void test_worker(void) {
    triada_sg_worker_t w;
    triada_sg_edge_t e;

    triada_sg_worker_init(&w);
    CHECK(w.filter_duration == 30);
    CHECK(w.level == 0 && w.duration == 0);

    /* first LOW merges into the initial {LOW, 0} accumulator */
    CHECK(triada_sg_worker_feed(&w, 0, 100, &e) == 0);
    CHECK(w.level == 0 && w.duration == 100);
    /* HIGH edge emits the accumulated LOW */
    CHECK(triada_sg_worker_feed(&w, 1, 500, &e) == 1);
    CHECK(e.level == 0 && e.duration == 100);
    CHECK(w.level == 1 && w.duration == 500);
    /* same-level pulse merges */
    CHECK(triada_sg_worker_feed(&w, 1, 30, &e) == 0);
    CHECK(w.duration == 530);
    /* sub-30us spike is folded into the current pulse (level kept) */
    CHECK(triada_sg_worker_feed(&w, 0, 29, &e) == 0);
    CHECK(w.level == 1 && w.duration == 559);
    /* 30us is not below the filter: level change emits */
    CHECK(triada_sg_worker_feed(&w, 0, 30, &e) == 1);
    CHECK(e.level == 1 && e.duration == 559);
    CHECK(w.level == 0 && w.duration == 30);
    /* NULL out is allowed */
    CHECK(triada_sg_worker_feed(&w, 1, 100, NULL) == 1);
    CHECK(w.level == 1 && w.duration == 100);
    CHECK(triada_sg_worker_feed(NULL, 1, 100, &e) == 0);

    /* custom filter duration (50 us) */
    triada_sg_worker_init(&w);
    triada_sg_worker_set_filter(&w, 50);
    CHECK(triada_sg_worker_feed(&w, 0, 30, &e) == 0); /* 30 < 50: merged */
    CHECK(triada_sg_worker_feed(&w, 1, 60, &e) == 1); /* 60 >= 50: emit LOW 30 */
    CHECK(e.level == 0 && e.duration == 30);
    CHECK(w.level == 1 && w.duration == 60);
    CHECK(triada_sg_worker_feed(&w, 0, 40, &e) == 0); /* 40 < 50: folded into HIGH */
    CHECK(w.level == 1 && w.duration == 100);
    CHECK(triada_sg_worker_feed(&w, 1, 50, &e) == 0); /* same level: merged */
    CHECK(w.level == 1 && w.duration == 150);
    CHECK(triada_sg_worker_feed(&w, 0, 60, &e) == 1);
    CHECK(e.level == 1 && e.duration == 150);

    /* output pairs always alternate levels */
    triada_sg_worker_init(&w);
    int last = -1, emissions = 0;
    for(int i = 0; i < 200; i++) {
        const uint8_t lvl = (uint8_t)(i & 1);
        uint32_t d = 100 + (uint32_t)((i * 37) % 300);
        if(i % 7 == 3) d = 10; /* glitch */
        if(triada_sg_worker_feed(&w, lvl, d, &e)) {
            CHECK(e.level != last);
            CHECK(e.duration > 0);
            last = e.level;
            emissions++;
        }
    }
    CHECK(emissions > 10);
}

/* ------------------------------------------------------------------ */
/* threshold RSSI state machine                                       */
/* ------------------------------------------------------------------ */

static void test_threshold(void) {
    triada_thr_rssi_t t;

    /* "-----" (-90 dBm) disables gating: always above, even at -120 dBm */
    triada_thr_rssi_init(&t, TRIADA_SG_RAW_THRESHOLD_MIN);
    CHECK(triada_thr_rssi_get(&t) == TRIADA_SG_RAW_THRESHOLD_MIN);
    CHECK(triada_thr_rssi_update(&t, -120.0f) == true);
    CHECK(triada_thr_rssi_update(&t, -40.0f) == true);
    CHECK(triada_thr_rssi_update(&t, 0.0f) == true);

    /* gating enabled (-85 dBm): starts "below" until a sample reaches it */
    triada_thr_rssi_init(&t, -85.0f);
    CHECK(t.low_count == 10);
    CHECK(triada_thr_rssi_update(&t, -90.0f) == false);
    CHECK(triada_thr_rssi_update(&t, -85.0f) == true); /* >= threshold recovers */
    CHECK(t.low_count == 0);
    /* 9 consecutive low ticks keep is_above true (hysteresis) */
    for(int i = 0; i < 9; i++) {
        CHECK(triada_thr_rssi_update(&t, -86.0f) == true);
        CHECK(t.low_count == (uint8_t)(i + 1));
    }
    /* the 10th drops */
    CHECK(triada_thr_rssi_update(&t, -86.0f) == false);
    CHECK(t.low_count == 10);
    /* stays low */
    CHECK(triada_thr_rssi_update(&t, -100.0f) == false);
    /* one above-threshold sample recovers immediately */
    CHECK(triada_thr_rssi_update(&t, -84.9f) == true);
    CHECK(t.low_count == 0);
    CHECK(triada_thr_rssi_update(&t, -84.0f) == true);

    /* threshold can be changed on the fly */
    triada_thr_rssi_set(&t, -70.0f);
    CHECK(triada_thr_rssi_get(&t) == -70.0f);
    CHECK(triada_thr_rssi_update(&t, -80.0f) == true); /* 1st low of 10 */
    for(int i = 0; i < 9; i++) (void)triada_thr_rssi_update(&t, -80.0f);
    CHECK(triada_thr_rssi_update(&t, -80.0f) == false);

    /* NULL safe */
    CHECK(triada_thr_rssi_update(NULL, -50.0f) == true);
    CHECK(triada_thr_rssi_get(NULL) == TRIADA_SG_RAW_THRESHOLD_MIN);
    triada_thr_rssi_set(NULL, -50.0f);
    triada_thr_rssi_init(NULL, -50.0f);
}

/* ------------------------------------------------------------------ */
/* streaming static decoders                                          */
/* ------------------------------------------------------------------ */

typedef struct {
    triada_static_rx_t rx;
    uint32_t fired_any;
    triada_static_frame_t last;
    int fires;
} feed_t;

static void feed_init(feed_t* f) {
    memset(f, 0, sizeof(*f));
    triada_static_rx_init(&f->rx);
}

static uint32_t feed_edge(feed_t* f, uint8_t level, uint32_t dur) {
    triada_static_event_t ev;
    uint32_t m = triada_static_rx_feed(&f->rx, level, dur, &ev);
    if(m) {
        f->fired_any |= m;
        f->fires++;
        for(int id = 0; id < (int)TRIADA_STATIC_COUNT; id++) {
            if(m & (1u << id)) f->last = ev.frames[id];
        }
    }
    return m;
}

/* Emit alternating level starting at LOW (level 0), merging same-level
 * durations like the worker output does not (strict alternation). */
static void feed_low(feed_t* f, uint32_t d) { feed_edge(f, 0, d); }
static void feed_high(feed_t* f, uint32_t d) { feed_edge(f, 1, d); }

/* CAME frame: header LOW, start HIGH, bits (1: LOW long+ HIGH short,
 * 0: LOW short + HIGH long), trailing LOW gap >= 4*TE emits. */
static void came_frame(feed_t* f, uint64_t key, uint8_t bits) {
    feed_low(f, 320u * 56u);
    feed_high(f, 320);
    for(int i = (int)bits - 1; i >= 0; i--) {
        if((key >> i) & 1u) {
            feed_low(f, 640);
            feed_high(f, 320);
        } else {
            feed_low(f, 320);
            feed_high(f, 640);
        }
    }
}

static void test_came(void) {
    feed_t f;
    feed_init(&f);
    came_frame(&f, 0xABCDEFu, 24);
    feed_low(&f, 5000); /* frame gap closing the frame */
    CHECK(f.fires == 1);
    CHECK(f.last.valid && f.last.id == TRIADA_STATIC_CAME);
    CHECK(strcmp(f.last.protocol, "CAME") == 0);
    CHECK(f.last.key == 0xABCDEFu);
    CHECK(f.last.bit_count == 24);
    CHECK(f.last.te_us == 320);

    /* 12-bit CAME key */
    feed_init(&f);
    came_frame(&f, 0xABCu, 12);
    feed_low(&f, 2000);
    CHECK(f.fires == 1);
    CHECK(f.last.key == 0xABCu && f.last.bit_count == 12);

    /* truncated frame (10 bits) does not fire */
    feed_init(&f);
    came_frame(&f, 0x3FFu, 10);
    feed_low(&f, 5000);
    CHECK(f.fires == 0);

    /* repeats: 3 frames give 3 callback fires (hash dedupe is receiver-side) */
    feed_init(&f);
    for(int r = 0; r < 3; r++) {
        came_frame(&f, 0x123456u, 24);
        feed_low(&f, 4000);
    }
    CHECK(f.fires == 3);
    CHECK(f.last.key == 0x123456u);

    /* reset() drops partial state */
    feed_init(&f);
    feed_low(&f, 320u * 56u);
    feed_high(&f, 320);
    feed_low(&f, 640);
    triada_static_rx_reset(&f.rx);
    feed_high(&f, 640);
    feed_low(&f, 5000);
    CHECK(f.fires == 0);
}

static void nf_frame(feed_t* f, uint64_t key, uint8_t bits) {
    feed_low(f, 700u * 36u);
    feed_high(f, 700);
    for(int i = (int)bits - 1; i >= 0; i--) {
        if((key >> i) & 1u) {
            feed_low(f, 1400);
            feed_high(f, 700);
        } else {
            feed_low(f, 700);
            feed_high(f, 1400);
        }
    }
}

static void test_nice_flo(void) {
    feed_t f;
    feed_init(&f);
    nf_frame(&f, 0x9ABCDEu, 24);
    feed_low(&f, 4000);
    CHECK(f.fires == 1);
    CHECK(f.last.valid && f.last.id == TRIADA_STATIC_NICE_FLO);
    CHECK(strcmp(f.last.protocol, "Nice FLO") == 0);
    CHECK(f.last.key == 0x9ABCDEu && f.last.bit_count == 24);
    CHECK(f.last.te_us == 700);

    feed_init(&f);
    nf_frame(&f, 0x345u, 12);
    feed_low(&f, 4000);
    CHECK(f.fires == 1 && f.last.key == 0x345u && f.last.bit_count == 12);

    /* 11 bits is below the 12-bit minimum */
    feed_init(&f);
    nf_frame(&f, 0x7FFu, 11);
    feed_low(&f, 4000);
    CHECK(f.fires == 0);
}

static void gt_frame(feed_t* f, uint32_t key) {
    feed_low(f, 350u * 47u);
    feed_high(f, 700); /* start bit = 2*TE */
    for(int i = 23; i >= 0; i--) {
        if((key >> i) & 1u) {
            feed_low(f, 700);
            feed_high(f, 350);
        } else {
            feed_low(f, 350);
            feed_high(f, 700);
        }
    }
}

static void test_gate_tx(void) {
    feed_t f;
    feed_init(&f);
    gt_frame(&f, 0x1A2B3Cu);
    feed_low(&f, 4000);
    CHECK(f.fires == 1);
    CHECK(f.last.valid && f.last.id == TRIADA_STATIC_GATETX);
    CHECK(strcmp(f.last.protocol, "GateTX") == 0);
    CHECK(f.last.key == 0x1A2B3Cu && f.last.bit_count == 24);
    CHECK(f.last.te_us == 350);

    /* a 23-bit frame does not fire */
    feed_init(&f);
    feed_low(&f, 350u * 47u);
    feed_high(&f, 700);
    for(int i = 22; i >= 0; i--) {
        feed_low(&f, 350);
        feed_high(&f, 700);
    }
    feed_low(&f, 4000);
    CHECK(f.fires == 0);
}

/* Linear: header LOW 42*TE, then for bits 9..1 HIGH/LOW pairs, bit 0 is the
 * final HIGH; the following guard LOW (42*TE) completes and emits the frame. */
static void lin_frame(feed_t* f, uint32_t key) {
    feed_low(f, 500u * 42u);
    for(int i = 9; i >= 1; i--) {
        if((key >> i) & 1u) {
            feed_high(f, 1500);
            feed_low(f, 500);
        } else {
            feed_high(f, 500);
            feed_low(f, 1500);
        }
    }
    feed_high(f, (key & 1u) ? 1500u : 500u);
}

static void test_linear(void) {
    feed_t f;
    feed_init(&f);
    lin_frame(&f, 0x2AAu);
    feed_low(&f, 500u * 42u); /* guard gap closes the frame */
    CHECK(f.fires == 1);
    CHECK(f.last.valid && f.last.id == TRIADA_STATIC_LINEAR);
    CHECK(strcmp(f.last.protocol, "Linear") == 0);
    CHECK(f.last.key == 0x2AAu && f.last.bit_count == 10);
    CHECK(f.last.te_us == 500);

    feed_init(&f);
    lin_frame(&f, 0x155u);
    feed_low(&f, 500u * 42u);
    CHECK(f.fires == 1 && f.last.key == 0x155u);

    /* guard gap too short (1 ms) is ignored: frame not completed */
    feed_init(&f);
    lin_frame(&f, 0x2AAu);
    feed_low(&f, 1000);
    CHECK(f.fires == 0);
}

/* Princeton: 24-bit, HIGH/LOW pairs (1: 3T/1T, 0: 1T/3T), stop HIGH 1T,
 * guard LOW 30T. The first frame only arms last_data; the second identical
 * frame fires (decoder's double-decode rule). */
static void pr_frame(feed_t* f, uint32_t key) {
    for(int i = 23; i >= 0; i--) {
        if((key >> i) & 1u) {
            feed_high(f, 1170);
            feed_low(f, 390);
        } else {
            feed_high(f, 390);
            feed_low(f, 1170);
        }
    }
    feed_high(f, 390); /* stop bit */
    feed_low(f, 390u * 30u);
}

static void test_princeton(void) {
    feed_t f;
    feed_init(&f);
    /* The 30*TE guard LOW of a frame is the 36*TE preamble match for the next
     * frame, so frame #1 arms the parser, #2 is remembered in last_data and
     * #3 (identical) fires. */
    feed_low(&f, 30000); /* leading idle too long for the 36*TE window */
    pr_frame(&f, 0x95D5D4u);
    CHECK(f.fires == 0);
    pr_frame(&f, 0x95D5D4u);
    CHECK(f.fires == 0); /* first identical decode stored in last_data */
    pr_frame(&f, 0x95D5D4u);
    CHECK(f.fires == 1);
    CHECK(f.last.valid && f.last.id == TRIADA_STATIC_PRINCETON);
    CHECK(strcmp(f.last.protocol, "Princeton") == 0);
    CHECK(f.last.key == 0x95D5D4u && f.last.bit_count == 24);
    CHECK(f.last.te_us >= 380 && f.last.te_us <= 400);
    CHECK(f.last.guard == 30);

    /* every further identical frame fires again */
    pr_frame(&f, 0x95D5D4u);
    CHECK(f.fires == 2);

    /* a different key needs its own double decode */
    pr_frame(&f, 0x123456u);
    CHECK(f.fires == 2);
    pr_frame(&f, 0x123456u);
    CHECK(f.fires == 3 && f.last.key == 0x123456u);

    /* reset() clears last_data: two frames arm it again before firing */
    triada_static_rx_reset(&f.rx);
    pr_frame(&f, 0x95D5D4u);
    CHECK(f.fires == 3);
    pr_frame(&f, 0x95D5D4u);
    CHECK(f.fires == 3);
    pr_frame(&f, 0x95D5D4u);
    CHECK(f.fires == 4);
}

static void test_multi_and_api(void) {
    triada_static_rx_t rx;
    triada_static_event_t ev;
    triada_static_frame_t fr;

    CHECK(triada_static_rx_feed(NULL, 1, 100, &ev) == 0);
    CHECK(triada_static_rx_feed(&rx, 1, 100, NULL) == 0);
    triada_static_rx_init(NULL);
    triada_static_rx_reset(NULL);
    memset(&ev, 0, sizeof(ev));
    triada_static_rx_init(&rx);

    /* noise never fires */
    uint32_t rng = 0x12345u;
    int fired = 0;
    for(int i = 0; i < 4000; i++) {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        uint32_t d = 100 + (rng % 3000);
        if(triada_static_rx_feed(&rx, (uint8_t)(i & 1), d, &ev)) fired++;
    }
    CHECK(fired == 0);

    /* event frames are cleared at entry: Fired frames carry the right id */
    feed_t f;
    feed_init(&f);
    gt_frame(&f, 0x0ABCDEu);
    feed_low(&f, 4000);
    CHECK(f.fires == 1);
    CHECK(f.last.id == TRIADA_STATIC_GATETX);
    CHECK(f.last.guard == 0);
    (void)fr;
}

int main(void) {
    test_worker();
    test_threshold();
    test_came();
    test_nice_flo();
    test_gate_tx();
    test_linear();
    test_princeton();
    test_multi_and_api();
    printf("triada_sg_worker tests: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
