/* test_rawrec.c - host tests for the Momentum Read RAW recorder + view model
 * (triada_rawrec.c, pure C11, MSVC). */

#include "triada_rawrec.h"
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

typedef struct {
    int32_t blocks[8][TRIADA_RAWREC_BLOCK];
    size_t counts[8];
    int nblocks;
} sink_t;

static void sink_cb(void* ctx, const int32_t* samples, size_t count) {
    sink_t* s = (sink_t*)ctx;
    if(s->nblocks < 8 && count <= TRIADA_RAWREC_BLOCK) {
        memcpy(s->blocks[s->nblocks], samples, count * sizeof(int32_t));
        s->counts[s->nblocks] = count;
    }
    s->nblocks++;
}

static void test_init_open_close(void) {
    triada_rawrec_t rr;
    sink_t sink;
    memset(&rr, 0xAA, sizeof(rr));
    memset(&sink, 0, sizeof(sink));

    triada_rawrec_init(&rr);
    CHECK(!rr.open && !rr.paused);
    CHECK(rr.ind == 0 && rr.sample_write == 0);
    CHECK(triada_rawrec_sample_count(&rr) == 0);
    CHECK(!triada_rawrec_is_open(&rr));
    CHECK(!triada_rawrec_is_paused(&rr));
    CHECK(triada_rawrec_close(&rr) == false);
    /* feed while closed does nothing */
    triada_rawrec_feed(&rr, 1, 300);
    CHECK(triada_rawrec_sample_count(&rr) == 0);

    CHECK(triada_rawrec_open(&rr, sink_cb, &sink));
    CHECK(triada_rawrec_is_open(&rr));
    CHECK(!triada_rawrec_is_paused(&rr));
    CHECK(triada_rawrec_sample_count(&rr) == 0);

    /* first stored edge: HIGH +duration (last_level starts false) */
    triada_rawrec_feed(&rr, 1, 300);
    CHECK(rr.ind == 1 && rr.block[0] == 300);
    CHECK(triada_rawrec_sample_count(&rr) == 1);
    /* same level again: dropped (last_level == level) */
    triada_rawrec_feed(&rr, 1, 400);
    CHECK(rr.ind == 1);
    /* LOW: stored negative */
    triada_rawrec_feed(&rr, 0, 120);
    CHECK(rr.ind == 2 && rr.block[1] == -120);
    /* <= 50 us is dropped (raw.c te_short = 50) and does not move last_level */
    triada_rawrec_feed(&rr, 1, 50);
    triada_rawrec_feed(&rr, 1, 40);
    CHECK(rr.ind == 2);
    /* 51 us is accepted */
    triada_rawrec_feed(&rr, 1, 51);
    CHECK(rr.ind == 3 && rr.block[2] == 51);
    /* >= 1 s duration is dropped */
    triada_rawrec_feed(&rr, 0, 1000000);
    CHECK(rr.ind == 3);
    triada_rawrec_feed(&rr, 0, 999999);
    CHECK(rr.ind == 4 && rr.block[3] == -999999);
    /* next level must flip again */
    triada_rawrec_feed(&rr, 1, 100);
    CHECK(rr.ind == 5 && rr.block[4] == 100);

    CHECK(sink.nblocks == 0); /* nothing flushed yet */
    CHECK(triada_rawrec_close(&rr) == true);
    CHECK(!triada_rawrec_is_open(&rr));
    CHECK(sink.nblocks == 1 && sink.counts[0] == 5);
    CHECK(sink.blocks[0][0] == 300 && sink.blocks[0][1] == -120 && sink.blocks[0][2] == 51 &&
          sink.blocks[0][3] == -999999 && sink.blocks[0][4] == 100);
    CHECK(rr.sample_write == 5 && rr.ind == 0);
    CHECK(triada_rawrec_sample_count(&rr) == 5);
    /* a second close flushes nothing */
    CHECK(triada_rawrec_close(&rr) == false);
    CHECK(sink.nblocks == 1);

    /* NULL safety */
    triada_rawrec_init(NULL);
    CHECK(!triada_rawrec_open(NULL, NULL, NULL));
    triada_rawrec_feed(NULL, 1, 100);
    triada_rawrec_pause(NULL, true);
    CHECK(!triada_rawrec_is_paused(NULL));
    CHECK(!triada_rawrec_is_open(NULL));
    CHECK(triada_rawrec_close(NULL) == false);
    CHECK(triada_rawrec_sample_count(NULL) == 0);
}

static void test_block_flush(void) {
    triada_rawrec_t rr;
    sink_t sink;
    memset(&sink, 0, sizeof(sink));
    triada_rawrec_init(&rr);
    CHECK(triada_rawrec_open(&rr, sink_cb, &sink));

    /* 512 alternating edges fill exactly one block -> immediate flush */
    for(int i = 0; i < 512; i++) {
        const uint8_t lvl = (uint8_t)((i + 1) & 1); /* starts HIGH */
        triada_rawrec_feed(&rr, lvl, (uint32_t)(200 + i));
    }
    CHECK(sink.nblocks == 1);
    CHECK(sink.counts[0] == 512);
    CHECK(sink.blocks[0][0] == 200);
    CHECK(sink.blocks[0][1] == -(201));
    CHECK(sink.blocks[0][511] == -(int32_t)(200 + 511)); /* index 511 -> LOW */
    CHECK(rr.sample_write == 512 && rr.ind == 0);
    CHECK(triada_rawrec_sample_count(&rr) == 512);

    /* a few more samples stay pending until close (last stored was LOW) */
    triada_rawrec_feed(&rr, 0, 111); /* same level: dropped */
    CHECK(rr.ind == 0);
    triada_rawrec_feed(&rr, 1, 222);
    CHECK(rr.ind == 1 && rr.block[0] == 222);
    CHECK(triada_rawrec_sample_count(&rr) == 513);
    CHECK(sink.nblocks == 1);
    CHECK(triada_rawrec_close(&rr) == true);
    CHECK(sink.nblocks == 2 && sink.counts[1] == 1 && sink.blocks[1][0] == 222);
    CHECK(rr.sample_write == 513);

    /* NULL callback still counts samples */
    triada_rawrec_init(&rr);
    CHECK(triada_rawrec_open(&rr, NULL, NULL));
    for(int i = 0; i < 600; i++) triada_rawrec_feed(&rr, (uint8_t)((i + 1) & 1), 100);
    CHECK(rr.sample_write == 512 && rr.ind == 88);
    CHECK(triada_rawrec_sample_count(&rr) == 600);
    CHECK(triada_rawrec_close(&rr) == true);
    CHECK(rr.sample_write == 600 && rr.ind == 0);
}

static void test_pause(void) {
    triada_rawrec_t rr;
    sink_t sink;
    memset(&sink, 0, sizeof(sink));
    triada_rawrec_init(&rr);
    CHECK(triada_rawrec_open(&rr, sink_cb, &sink));

    triada_rawrec_feed(&rr, 1, 300); /* stored +300, last_level=HIGH */
    CHECK(rr.ind == 1);
    triada_rawrec_pause(&rr, true);
    CHECK(triada_rawrec_is_paused(&rr));
    triada_rawrec_feed(&rr, 0, 500); /* ignored while paused */
    triada_rawrec_feed(&rr, 1, 500);
    triada_rawrec_feed(&rr, 0, 500);
    CHECK(rr.ind == 1);
    /* pause state is idempotent */
    triada_rawrec_pause(&rr, true);
    triada_rawrec_pause(&rr, false);
    CHECK(!triada_rawrec_is_paused(&rr));
    /* last_level was HIGH before the pause: a LOW is stored */
    triada_rawrec_feed(&rr, 0, 700);
    CHECK(rr.ind == 2 && rr.block[1] == -700);

    /* paused at a block boundary: close still flushes pending data */
    triada_rawrec_pause(&rr, true);
    CHECK(triada_rawrec_close(&rr) == true);
    CHECK(sink.nblocks == 1 && sink.counts[0] == 2 && sink.blocks[0][0] == 300 &&
          sink.blocks[0][1] == -700);
}

static void test_worker_integration(void) {
    /* worker-filtered edges (30 us spike folded, same-level merged) feed the
     * recorder exactly like Momentum: worker -> receiver_decode -> raw feed */
    triada_rawrec_t rr;
    sink_t sink;
    memset(&sink, 0, sizeof(sink));
    triada_rawrec_init(&rr);
    CHECK(triada_rawrec_open(&rr, sink_cb, &sink));
    triada_sg_worker_t w;
    triada_sg_worker_init(&w);

    /* raw stream: idle LOW 40000, HIGH 300, glitch LOW 10, HIGH 200 (merged
     * into HIGH 500), LOW 400, HIGH 20 (folded into LOW -> 420), LOW 100? ->
     * next HIGH emits LOW 420 */
    const struct {
        uint8_t lvl;
        uint32_t dur;
    } raw[] = {
        {0, 40000}, {1, 300}, {0, 10}, {1, 200}, {0, 400}, {1, 20},
        {1, 100},   {0, 250}, {1, 600}, {0, 500},
    };
    triada_sg_edge_t e;
    for(size_t i = 0; i < sizeof(raw) / sizeof(raw[0]); i++) {
        if(triada_sg_worker_feed(&w, raw[i].lvl, raw[i].dur, &e)) {
            triada_rawrec_feed(&rr, e.level, e.duration);
        }
    }
    /* emitted edges: (LOW 40000), (HIGH 500), (LOW 420), (HIGH 700), ... last
     * pending edge is flushed by the next edge/worker; close flushes block */
    triada_rawrec_close(&rr);
    CHECK(sink.nblocks == 1);
    /* first emitted edge is LOW <= 50? no: 40000 -> but last_level starts
     * false (LOW); raw.c rule last_level != level -> LOW equals false: the
     * leading LOW of the first edge is skipped, HIGH 500 is stored! */
    /* worker emitted: (LOW 40000) (HIGH 510) (LOW 420) (HIGH 100) (LOW 250)
     * (HIGH 600); raw.c drops the leading LOW (last_level starts false) */
    CHECK(sink.counts[0] == 5);
    CHECK(sink.blocks[0][0] == 510);
    CHECK(sink.blocks[0][1] == -420);
    CHECK(sink.blocks[0][2] == 100);
    CHECK(sink.blocks[0][3] == -250);
    CHECK(sink.blocks[0][4] == 600);

    /* a LOW first edge followed by HIGH: LOW skipped (last_level false) */
    triada_rawrec_init(&rr);
    memset(&sink, 0, sizeof(sink));
    CHECK(triada_rawrec_open(&rr, sink_cb, &sink));
    triada_rawrec_feed(&rr, 0, 500); /* LOW == last_level(false): dropped */
    CHECK(rr.ind == 0);
    triada_rawrec_feed(&rr, 1, 500);
    CHECK(rr.ind == 1 && rr.block[0] == 500);
}

static void test_rssi_bar(void) {
    CHECK(triada_rawrec_rssi_bar(-120) == 0);
    CHECK(triada_rawrec_rssi_bar(-91) == 0);
    CHECK(triada_rawrec_rssi_bar(-90) == 0);
    CHECK(triada_rawrec_rssi_bar(-87) == 1);  /* 3 / 2.7 = 1.11 */
    CHECK(triada_rawrec_rssi_bar(-60) == 11); /* 30 / 2.7 = 11.11 */
    CHECK(triada_rawrec_rssi_bar(-35) == 20); /* 55 / 2.7 = 20.37 */
    CHECK(triada_rawrec_rssi_bar(0) == 33);   /* 90 / 2.7 = 33.33 */
    CHECK(triada_rawrec_rssi_bar(127) == 80); /* clamped to 255? 217/2.7=80 */
    /* large values clamp at 255 */
    CHECK(triada_rawrec_rssi_bar(127) <= 255);
}

static void test_view_trace(void) {
    triada_rawrec_t rr;
    triada_rawrec_init(&rr);
    triada_rawrec_view_reset(&rr);
    CHECK(rr.rssi_head == 0 && !rr.rssi_wrapped && rr.rssi_cur == 0);

    /* trace=true pushes and advances the cursor */
    triada_rawrec_view_rssi(&rr, -60, true);
    CHECK(rr.rssi_cur == 11 && rr.rssi_dbm == -60);
    CHECK(rr.rssi_head == 1 && rr.rssi_hist[0] == 11 && !rr.rssi_wrapped);
    triada_rawrec_view_rssi(&rr, -35, true);
    CHECK(rr.rssi_head == 2 && rr.rssi_hist[1] == 20);

    /* trace=false overwrites the current slot without advancing */
    triada_rawrec_view_rssi(&rr, -87, false);
    CHECK(rr.rssi_head == 2 && rr.rssi_hist[2] == 1 && rr.rssi_cur == 1);
    triada_rawrec_view_rssi(&rr, -91, false);
    CHECK(rr.rssi_head == 2 && rr.rssi_hist[2] == 0);

    /* fill the ring to 100 entries: wraps, head returns to 0 */
    for(int i = 0; i < 98; i++) triada_rawrec_view_rssi(&rr, -60, true);
    CHECK(rr.rssi_head == 0 && rr.rssi_wrapped);
    CHECK(rr.rssi_hist[99] == 11);
    /* next trace overwrites slot 0 and moves to 1 */
    triada_rawrec_view_rssi(&rr, -35, true);
    CHECK(rr.rssi_head == 1 && rr.rssi_wrapped && rr.rssi_hist[0] == 20);
    /* below-threshold sample overwrites slot 1 in place */
    triada_rawrec_view_rssi(&rr, -95, false);
    CHECK(rr.rssi_head == 1 && rr.rssi_hist[1] == 0);

    /* view_reset clears the cursor/wrap/current bar, keeps the ring bytes */
    triada_rawrec_view_reset(&rr);
    CHECK(rr.rssi_head == 0 && !rr.rssi_wrapped && rr.rssi_cur == 0);
    CHECK(rr.rssi_hist[0] == 20);

    /* NULL safe */
    triada_rawrec_view_reset(NULL);
    triada_rawrec_view_rssi(NULL, -50, true);
}

int main(void) {
    test_init_open_close();
    test_block_flush();
    test_pause();
    test_worker_integration();
    test_rssi_bar();
    test_view_trace();
    printf("triada_rawrec tests: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
