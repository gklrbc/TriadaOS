/* Host tests for the g5 protocol pack: Hay21, X10, GangQi, Beninca ARC.
 * Waveforms are synthesised from Momentum's encoder layouts (hay21.c and
 * gangqi.c get_upload, beninca_arc.c encoder_get_upload) and, for X10 (which
 * has no encoder), from the packet layout documented in x10.c itself. */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "triada_proto_extra.h"

static int g_checks = 0;
static int g_failed = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        g_checks++;                                                            \
        if(!(cond)) {                                                          \
            g_failed++;                                                        \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
        }                                                                      \
    } while(0)

#define MAXP 8192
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

static bool dec(const wave_t* w, size_t skip, triada_proto_extra_t* out) {
    uint8_t fl = (skip < w->n) ? w->lv[skip] : 0u;
    return triada_proto_g5_analyze(w->d + skip, w->n - skip, fl, out);
}

static void w_jitter(const wave_t* src, wave_t* dst) {
    memcpy(dst, src, sizeof(*dst));
    for(size_t i = 0; i < dst->n; i++) {
        uint32_t v = dst->d[i];
        if(v < 1000u) continue; /* keep data pulses stable, jitter headers/gaps */
        v = (i & 1u) ? (v * 105u) / 100u : (v * 95u) / 100u;
        if(v == 0u) v = 1u;
        if(v > 65535u) v = 65535u;
        dst->d[i] = (uint16_t)v;
    }
}

/* ---------------- Hay21 (encoder get_upload) ---------------- */

static void add_hay21_frame(wave_t* w, uint64_t key) {
    /* 21 bits: 1 = H 700 + L 300, 0 = H 300 + L 700; the last bit's LOW is
     * the 6*long (4200 us) inter-frame gap. */
    for(int i = 21; i > 0; i--) {
        if((key >> (i - 1)) & 1u) {
            w_emit(w, 1, 700);
            w_emit(w, 0, (i == 1) ? 4200u : 300u);
        } else {
            w_emit(w, 1, 300);
            w_emit(w, 0, (i == 1) ? 4200u : 700u);
        }
    }
}

static void add_hay21(wave_t* w, uint64_t key, int frames) {
    w_emit(w, 0, 4200); /* leading gap */
    for(int i = 0; i < frames; i++) add_hay21_frame(w, key);
}

/* ---------------- X10 (packet layout from x10.c header) ---------------- */

static uint32_t x10_key(uint8_t id, uint8_t cmd) {
    /* SSSSSSSS ^inverted DDDDDDDD ^inverted */
    return ((uint32_t)id << 24) | ((uint32_t)(uint8_t)(~id) << 16) |
           ((uint32_t)cmd << 8) | (uint32_t)(uint8_t)(~cmd);
}

static void add_x10_packet(wave_t* w, uint32_t key) {
    w_emit(w, 1, 9600);  /* preamble HIGH 16*TE */
    w_emit(w, 0, 4800);  /* preamble LOW 8*TE */
    for(int i = 31; i >= 0; i--) {
        w_emit(w, 1, 600);
        w_emit(w, 0, ((key >> i) & 1u) ? 1800u : 600u);
    }
    w_emit(w, 1, 600);   /* trailing HIGH TE closes the frame */
    w_emit(w, 0, 43200); /* packet gap 72*TE */
}

/* ---------------- GangQi (encoder get_upload) ---------------- */

static uint64_t gangqi_key(uint32_t serial, uint8_t btn) {
    /* data34 = serial[33:14] | btn[13:10] | bytesum[9:2] | 2'b00,
     * bytesum = 0xC8 - serial_hi - serial_lo - (0xD0 | btn). */
    uint8_t sh = (uint8_t)((serial >> 8) & 0xFFu);
    uint8_t sl = (uint8_t)(serial & 0xFFu);
    uint8_t cab = (uint8_t)(0xD0u | (btn & 0x0Fu));
    uint8_t sum = (uint8_t)(0xC8u - sh - sl - cab);
    return (((uint64_t)(serial & 0xFFFFFu) << 14) | ((uint64_t)(btn & 0x0Fu) << 10) |
            ((uint64_t)sum << 2));
}

static void add_gangqi_frame(wave_t* w, uint64_t key) {
    /* 34 bits: 1 = H 1200 + L 500, 0 = H 500 + L 1200; the last bit's LOW is
     * the 4*short + delta (2200 us) inter-frame gap. */
    for(int i = 34; i > 0; i--) {
        if((key >> (i - 1)) & 1u) {
            w_emit(w, 1, 1200);
            w_emit(w, 0, (i == 1) ? 2200u : 500u);
        } else {
            w_emit(w, 1, 500);
            w_emit(w, 0, (i == 1) ? 2200u : 1200u);
        }
    }
}

static void add_gangqi(wave_t* w, uint64_t key, int frames) {
    w_emit(w, 0, 2200); /* leading gap */
    for(int i = 0; i < frames; i++) add_gangqi_frame(w, key);
}

/* ---------------- Beninca ARC (encoder get_upload) ---------------- */

static void add_beninca_frame(wave_t* w, uint64_t d1, uint64_t d2) {
    /* 128 bits as two halves: 1 = H 300 + L 600, 0 = H 600 + L 300, then a
     * stop bit HIGH 300 and a 15*long (9000 us) packet gap. */
    for(int half = 0; half < 2; half++) {
        uint64_t v = half ? d2 : d1;
        for(int i = 64; i > 0; i--) {
            if((v >> (i - 1)) & 1u) {
                w_emit(w, 1, 300);
                w_emit(w, 0, 600);
            } else {
                w_emit(w, 1, 600);
                w_emit(w, 0, 300);
            }
        }
    }
    w_emit(w, 1, 300);  /* stop bit */
    w_emit(w, 0, 9000); /* gap between packets */
}

static void add_beninca(wave_t* w, uint64_t d1, uint64_t d2, int packets) {
    w_emit(w, 0, 9000); /* leading gap */
    for(int i = 0; i < packets; i++) add_beninca_frame(w, d1, d2);
}

/* ---------------- per-protocol test bodies ---------------- */

static void test_hay21(void) {
    /* Key samples from the reference decoder comments (21 bits). */
    const uint64_t keyA = 0x14A84AULL;
    const uint64_t keyB = 0x078854ULL;
    wave_t w, wj;
    triada_proto_extra_t out;

    w_reset(&w);
    add_hay21(&w, keyA, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.valid);
    CHECK(strcmp(out.protocol, "Hay21") == 0);
    CHECK(out.key == keyA);
    CHECK(out.bit_count == 21);
    CHECK(out.te_us == 300);
    CHECK(out.repeats == 1);
    CHECK(out.sync_ratio == 0);

    w_jitter(&w, &wj);
    CHECK(dec(&wj, 0, &out));
    CHECK(strcmp(out.protocol, "Hay21") == 0);
    CHECK(out.key == keyA);

    /* Chained frames: every other frame decodes (gap re-arm), so 4 frames
     * give 2 reported repeats. */
    w_reset(&w);
    add_hay21(&w, keyA, 4);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyA);
    CHECK(out.repeats == 2);

    w_reset(&w);
    add_hay21(&w, keyB, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyB);
    CHECK(out.key != keyA);

    /* wrong header gap (6000 us instead of 4200 +- 450) */
    w_reset(&w);
    w_emit(&w, 1, 700); /* first bit's HIGH */
    w_emit(&w, 0, 6000);
    for(int i = 20; i > 0; i--) {
        if((keyA >> (i - 1)) & 1u) {
            w_emit(&w, 1, 700);
            w_emit(&w, 0, (i == 1) ? 4200u : 300u);
        } else {
            w_emit(&w, 1, 300);
            w_emit(&w, 0, (i == 1) ? 4200u : 700u);
        }
    }
    CHECK(!dec(&w, 0, &out));

    /* truncated: only 10 bits then gap */
    w_reset(&w);
    w_emit(&w, 0, 4200);
    for(int i = 21; i > 11; i--) {
        if((keyA >> (i - 1)) & 1u) {
            w_emit(&w, 1, 700);
            w_emit(&w, 0, 300);
        } else {
            w_emit(&w, 1, 300);
            w_emit(&w, 0, 700);
        }
    }
    w_emit(&w, 1, 700);
    w_emit(&w, 0, 4200);
    CHECK(!dec(&w, 0, &out));

    /* parity flip: starts on HIGH, later frame still decodes */
    w_reset(&w);
    add_hay21(&w, keyA, 2);
    CHECK(dec(&w, 1, &out));
    CHECK(strcmp(out.protocol, "Hay21") == 0);
    CHECK(out.key == keyA);
    CHECK(out.repeats == 1);

    /* 21-bit key mask */
    w_reset(&w);
    add_hay21(&w, keyA, 1);
    CHECK(dec(&w, 0, &out));
    CHECK((out.key >> 21) == 0);
}

static void test_x10(void) {
    const uint32_t keyA = x10_key(0x4A, 0x08);
    const uint32_t keyB = x10_key(0x2C, 0x1A);
    wave_t w, wj;
    triada_proto_extra_t out;

    w_reset(&w);
    add_x10_packet(&w, keyA);
    CHECK(dec(&w, 0, &out));
    CHECK(out.valid);
    CHECK(strcmp(out.protocol, "X10") == 0);
    CHECK(out.key == keyA);
    CHECK(out.bit_count == 32);
    CHECK(out.te_us == 600);
    CHECK(out.repeats == 1);
    CHECK(out.sync_ratio == 16);
    CHECK((((out.key >> 24) ^ (out.key >> 16)) & 0xFFu) == 0xFFu);
    CHECK((((out.key >> 8) ^ out.key) & 0xFFu) == 0xFFu);

    w_jitter(&w, &wj);
    CHECK(dec(&wj, 0, &out));
    CHECK(strcmp(out.protocol, "X10") == 0);
    CHECK(out.key == keyA);

    w_reset(&w);
    add_x10_packet(&w, keyA);
    add_x10_packet(&w, keyA);
    add_x10_packet(&w, keyA);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyA);
    CHECK(out.repeats == 3);

    w_reset(&w);
    add_x10_packet(&w, keyB);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyB);
    CHECK(out.key != keyA);

    /* wrong preamble HIGH (8000 us, outside 9600 +- 700) */
    w_reset(&w);
    w_emit(&w, 1, 8000);
    w_emit(&w, 0, 4800);
    for(int i = 31; i >= 0; i--) {
        w_emit(&w, 1, 600);
        w_emit(&w, 0, ((keyA >> i) & 1u) ? 1800u : 600u);
    }
    w_emit(&w, 1, 600);
    w_emit(&w, 0, 43200);
    CHECK(!dec(&w, 0, &out));

    /* truncated: only 16 bits, then the closing HIGH TE */
    w_reset(&w);
    w_emit(&w, 1, 9600);
    w_emit(&w, 0, 4800);
    for(int i = 31; i >= 16; i--) {
        w_emit(&w, 1, 600);
        w_emit(&w, 0, ((keyA >> i) & 1u) ? 1800u : 600u);
    }
    w_emit(&w, 1, 600);
    w_emit(&w, 0, 43200);
    CHECK(!dec(&w, 0, &out));

    /* broken complement bytes: validate() must reject */
    w_reset(&w);
    add_x10_packet(&w, 0x12345678u);
    CHECK(!dec(&w, 0, &out));

    /* parity flip: starts on the preamble LOW; packet 2 decodes */
    w_reset(&w);
    add_x10_packet(&w, keyA);
    add_x10_packet(&w, keyA);
    CHECK(dec(&w, 1, &out));
    CHECK(strcmp(out.protocol, "X10") == 0);
    CHECK(out.key == keyA);
    CHECK(out.repeats == 1);
}

static void test_gangqi(void) {
    const uint64_t keyA = gangqi_key(0x12345u, 0x0Du);
    const uint64_t keyB = gangqi_key(0x54321u, 0x0Eu);
    wave_t w, wj;
    triada_proto_extra_t out;

    w_reset(&w);
    add_gangqi(&w, keyA, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.valid);
    CHECK(strcmp(out.protocol, "GangQi") == 0);
    CHECK(out.key == keyA);
    CHECK(out.bit_count == 34);
    CHECK(out.te_us == 500);
    CHECK(out.repeats == 1);
    CHECK(out.sync_ratio == 0);

    w_jitter(&w, &wj);
    CHECK(dec(&wj, 0, &out));
    CHECK(strcmp(out.protocol, "GangQi") == 0);
    CHECK(out.key == keyA);

    /* chained frames: every other one decodes */
    w_reset(&w);
    add_gangqi(&w, keyA, 4);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyA);
    CHECK(out.repeats == 2);

    w_reset(&w);
    add_gangqi(&w, keyB, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyB);
    CHECK(out.key != keyA);

    /* wrong leading gap (1500 us, outside 2400 +- 600) */
    w_reset(&w);
    w_emit(&w, 0, 1500);
    add_gangqi_frame(&w, keyA);
    w_emit(&w, 0, 2200);
    CHECK(!dec(&w, 0, &out));

    /* truncated: only 12 bits then gap */
    w_reset(&w);
    w_emit(&w, 0, 2200);
    for(int i = 34; i > 22; i--) {
        if((keyA >> (i - 1)) & 1u) {
            w_emit(&w, 1, 1200);
            w_emit(&w, 0, 500);
        } else {
            w_emit(&w, 1, 500);
            w_emit(&w, 0, 1200);
        }
    }
    w_emit(&w, 1, 500);
    w_emit(&w, 0, 2200);
    CHECK(!dec(&w, 0, &out));

    /* parity flip: starts on HIGH, second frame decodes */
    w_reset(&w);
    add_gangqi(&w, keyA, 2);
    CHECK(dec(&w, 1, &out));
    CHECK(strcmp(out.protocol, "GangQi") == 0);
    CHECK(out.key == keyA);
    CHECK(out.repeats == 1);

    /* 34-bit key mask */
    w_reset(&w);
    add_gangqi(&w, keyA, 1);
    CHECK(dec(&w, 0, &out));
    CHECK((out.key >> 34) == 0);
}

static void test_beninca(void) {
    const uint64_t d1A = 0x1122334455667788ULL;
    const uint64_t d2A = 0x99AABBCCDDEEFF00ULL;
    const uint64_t d1B = 0x0F0E0D0C0B0A0908ULL;
    const uint64_t d2B = 0x0706050403020100ULL;
    wave_t w, wj;
    triada_proto_extra_t out;

    w_reset(&w);
    add_beninca(&w, d1A, d2A, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.valid);
    CHECK(strcmp(out.protocol, "Beninca ARC") == 0);
    CHECK(out.key == d1A); /* Key field = first 64-bit half */
    CHECK(out.bit_count == 128);
    CHECK(out.te_us == 300);
    CHECK(out.repeats == 1);
    CHECK(out.sync_ratio == 0);

    w_jitter(&w, &wj);
    CHECK(dec(&wj, 0, &out));
    CHECK(strcmp(out.protocol, "Beninca ARC") == 0);
    CHECK(out.key == d1A);

    /* every packet decodes (frame closes on the stop-bit HIGH) */
    w_reset(&w);
    add_beninca(&w, d1A, d2A, 3);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == d1A);
    CHECK(out.repeats == 3);

    w_reset(&w);
    add_beninca(&w, d1B, d2B, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == d1B);
    CHECK(out.key != d1A);

    /* same Key half, different Data half: not an identical repeat */
    w_reset(&w);
    w_emit(&w, 0, 9000);
    add_beninca_frame(&w, d1A, d2A);
    add_beninca_frame(&w, d1A, d2B);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == d1A);
    CHECK(out.repeats == 1);

    /* wrong leading gap (5000 us, outside 9600 +- 2325) */
    w_reset(&w);
    w_emit(&w, 0, 5000);
    add_beninca_frame(&w, d1A, d2A);
    CHECK(!dec(&w, 0, &out));

    /* truncated: only 40 bits then stop bit + gap */
    w_reset(&w);
    w_emit(&w, 0, 9000);
    for(int i = 64; i > 24; i--) {
        if((d1A >> (i - 1)) & 1u) {
            w_emit(&w, 1, 300);
            w_emit(&w, 0, 600);
        } else {
            w_emit(&w, 1, 600);
            w_emit(&w, 0, 300);
        }
    }
    w_emit(&w, 1, 300);
    w_emit(&w, 0, 9000);
    CHECK(!dec(&w, 0, &out));

    /* parity flip: starts on HIGH, packet 2 decodes */
    w_reset(&w);
    add_beninca(&w, d1A, d2A, 2);
    CHECK(dec(&w, 1, &out));
    CHECK(strcmp(out.protocol, "Beninca ARC") == 0);
    CHECK(out.key == d1A);
    CHECK(out.repeats == 1);
}

static void test_rejects_and_api(void) {
    wave_t w;
    triada_proto_extra_t out;
    const uint16_t tiny[8] = {15000, 430, 870, 430, 870, 430, 870, 430};

    /* noise: no arming gaps or headers anywhere in range */
    w_reset(&w);
    for(int i = 0; i < 300; i++) w_emit(&w, (uint8_t)(i & 1), 500u + (uint32_t)((i * 173u) % 900u));
    CHECK(!dec(&w, 0, &out));

    CHECK(!triada_proto_g5_analyze(NULL, 10, 0, &out));
    CHECK(!triada_proto_g5_analyze(tiny, 0, 0, &out));
    CHECK(!triada_proto_g5_analyze(tiny, 1, 0, &out));
    CHECK(!triada_proto_g5_analyze(tiny, 8, 0, NULL));
    memset(&out, 0xAA, sizeof(out));
    CHECK(!triada_proto_g5_analyze(tiny, 3, 0, &out));
    CHECK(!out.valid);
    CHECK(out.protocol[0] == '\0');

    /* inverted first level on a garbage capture: still no match, no crash */
    CHECK(!triada_proto_g5_analyze(tiny, 8, 1, &out));
    CHECK(!out.valid);
}

int main(void) {
    test_hay21();
    test_x10();
    test_gangqi();
    test_beninca();
    test_rejects_and_api();
    printf("triada_proto_g5 tests: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
