/* Host tests for the g3 protocol pack: Marantec, Marantec24, Hormann HSM,
 * Cham_Code. Waveforms are synthesised from Momentum's encoder layouts. */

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

#define MAXP 4096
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

static void w_idle(wave_t* w) {
    w_emit(w, 0, 65535u);
}

static void w_jitter(const wave_t* src, wave_t* dst) {
    memcpy(dst, src, sizeof(*dst));
    for(size_t i = 0; i < dst->n; i++) {
        uint32_t v = dst->d[i];
        if(v < 1000u) continue; /* keep header/gaps stable, jitter data pulses */
        v = (i & 1u) ? (v * 105u) / 100u : (v * 95u) / 100u;
        if(v == 0u) v = 1u;
        if(v > 65535u) v = 65535u;
        dst->d[i] = (uint16_t)v;
    }
}

static bool dec(const wave_t* w, size_t skip, triada_proto_extra_t* out) {
    uint8_t fl = (skip < w->n) ? w->lv[skip] : 0u;
    return triada_proto_g3_analyze(w->d + skip, w->n - skip, fl, out);
}

/* ---------------- Manchester encoder (components/toolbox) ---------------- */

typedef struct {
    bool prev;
    int step;
} menc_t;

/* Returns the symbol result (0=ShortLow,1=LongLow,2=LongHigh,3=ShortHigh);
 * *adv is false when the caller must advance again with the same bit. */
static int menc_adv(menc_t* s, bool curr, bool* adv) {
    *adv = true;
    if(s->step == 0) {
        s->prev = curr;
        s->step = 1;
        return curr ? 0 : 3;
    }
    if(s->step == 1) {
        int r = ((int)s->prev << 1) | (int)curr;
        if(curr == s->prev) {
            s->step = 2;
            *adv = false;
            return r;
        }
        s->prev = curr;
        return r;
    }
    {
        int r = curr ? 0 : 3;
        s->prev = curr;
        s->step = 1;
        return r;
    }
}

static int menc_fin(menc_t* s) {
    s->step = 0;
    return ((int)s->prev << 1) | (int)s->prev;
}

/* ---------------- Marantec ---------------- */

static void mar_sym(wave_t* w, int r) {
    switch(r) {
    case 0: w_emit(w, 0, 1000); break;
    case 1: w_emit(w, 0, 2000); break;
    case 2: w_emit(w, 1, 2000); break;
    default: w_emit(w, 1, 1000); break;
    }
}

static void mar_emit_bit(wave_t* w, menc_t* e, bool bit) {
    bool adv = false;
    int r = menc_adv(e, bit, &adv);
    if(!adv) {
        mar_sym(w, r);
        r = menc_adv(e, bit, &adv);
    }
    mar_sym(w, r);
}

static void add_marantec(wave_t* w, uint64_t key) {
    menc_t e = {false, 0};
    mar_emit_bit(w, &e, (key >> 48) & 1u);
    w_emit(w, 0, 10000);
    for(int i = 47; i >= 0; i--) {
        mar_emit_bit(w, &e, (key >> i) & 1u);
    }
    mar_sym(w, menc_fin(&e));
}

/* ---------------- Marantec24 ---------------- */

static void add_m24_frame(wave_t* w, uint32_t key) {
    /* Bits 23..1 use normal LOW gaps; bit 0 rides the 14400 us frame gap. */
    for(int i = 23; i >= 1; i--) {
        if((key >> i) & 1u) {
            w_emit(w, 1, 800);
            w_emit(w, 0, 3200);
        } else {
            w_emit(w, 1, 1600);
            w_emit(w, 0, 2400);
        }
    }
    w_emit(w, 1, (key & 1u) ? 800u : 1600u);
    w_emit(w, 0, 14400); /* gap closes the frame and opens the next */
}

static void add_marantec24(wave_t* w, uint32_t key, int frames) {
    w_emit(w, 0, 14400); /* leading gap */
    for(int i = 0; i < frames; i++) add_m24_frame(w, key);
}

/* ---------------- Hormann HSM ---------------- */

static void add_hormann_frame(wave_t* w, uint64_t key) {
    w_emit(w, 1, 12000);
    w_emit(w, 0, 500);
    for(int i = 43; i >= 0; i--) {
        if((key >> i) & 1u) {
            w_emit(w, 1, 1000);
            w_emit(w, 0, 500);
        } else {
            w_emit(w, 1, 500);
            w_emit(w, 0, 1000);
        }
    }
}

static void add_hormann(wave_t* w, uint64_t key, int frames) {
    for(int i = 0; i < frames; i++) add_hormann_frame(w, key);
}

/* ---------------- Chamberlain code ---------------- */

static uint64_t ch_enc_bit(bool one) {
    return one ? 0x3u : 0x7u;
}

static void add_chamb_frame(wave_t* w, uint64_t key, int bits) {
    uint64_t code = 0;
    for(int i = bits - 1; i >= 0; i--) {
        code = (code << 4) | ch_enc_bit(((key >> i) & 1u) != 0u);
    }
    uint64_t data;
    int nbits;
    if(bits == 7) {
        data = ((code >> 4) << 16) | ((code & 0xF) << 4) | 0x10000001101ULL;
        nbits = 44;
    } else if(bits == 8) {
        data = ((code >> 12) << 16) | ((code & 0xFF) << 4) | 0x1000001001ULL;
        nbits = 40;
    } else {
        data = (code << 4) | 0x10000000001ULL;
        nbits = 44;
    }
    uint8_t arr[128];
    int n = 0;
    for(int i = 0; i < 36; i++) arr[n++] = 0;
    for(int i = nbits - 1; i >= 0; i--) arr[n++] = (uint8_t)((data >> i) & 1u);
    int prev = -1;
    uint32_t run = 0;
    for(int i = 0; i < n; i++) {
        int lv = arr[i];
        if(lv == prev) {
            run += 1000u;
        } else {
            if(prev >= 0) w_emit(w, (uint8_t)prev, run);
            prev = lv;
            run = 1000u;
        }
    }
    if(prev >= 0) w_emit(w, (uint8_t)prev, run);
}

/* ---------------- per-protocol test bodies ---------------- */

static void test_marantec(void) {
    const uint64_t keyA = 0x1300710DF869FULL;
    const uint64_t keyB = 0x1A5C3E7F01B2DULL;
    wave_t w, wj;
    triada_proto_extra_t out;

    w_reset(&w);
    add_marantec(&w, keyA);
    CHECK(dec(&w, 0, &out));
    CHECK(out.valid);
    CHECK(strcmp(out.protocol, "Marantec") == 0);
    CHECK(out.key == keyA);
    CHECK(out.bit_count == 49);
    CHECK(out.te_us == 1000);
    CHECK(out.repeats == 1);

    w_jitter(&w, &wj);
    CHECK(dec(&wj, 0, &out));
    CHECK(strcmp(out.protocol, "Marantec") == 0);
    CHECK(out.key == keyA);

    w_reset(&w);
    add_marantec(&w, keyA);
    add_marantec(&w, keyA);
    add_marantec(&w, keyA);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyA);
    CHECK(out.repeats == 3);

    w_reset(&w);
    add_marantec(&w, keyB);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyB);
    CHECK(out.key != keyA);

    /* wrong header gap */
    w_reset(&w);
    {
        menc_t e = {false, 0};
        mar_emit_bit(&w, &e, (keyA >> 48) & 1u);
        w_emit(&w, 0, 6000);
        for(int i = 47; i >= 0; i--) mar_emit_bit(&w, &e, (keyA >> i) & 1u);
        mar_sym(&w, menc_fin(&e));
    }
    CHECK(!dec(&w, 0, &out));

    /* truncated: only 24 bits then gap */
    w_reset(&w);
    {
        menc_t e = {false, 0};
        mar_emit_bit(&w, &e, (keyA >> 48) & 1u);
        w_emit(&w, 0, 10000);
        for(int i = 47; i >= 24; i--) mar_emit_bit(&w, &e, (keyA >> i) & 1u);
        mar_sym(&w, menc_fin(&e));
    }
    CHECK(!dec(&w, 0, &out));

    /* starts on HIGH: first frame lost, later frames still decode */
    w_reset(&w);
    add_marantec(&w, keyA);
    add_marantec(&w, keyA);
    CHECK(dec(&w, 1, &out));
    CHECK(strcmp(out.protocol, "Marantec") == 0);
    CHECK(out.key == keyA);
}

static void test_marantec24(void) {
    const uint32_t keyA = 0xAC05C4u;
    const uint32_t keyB = 0x5A3C96u;
    wave_t w, wj;
    triada_proto_extra_t out;

    w_reset(&w);
    add_marantec24(&w, keyA, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.valid);
    CHECK(strcmp(out.protocol, "Marantec24") == 0);
    CHECK(out.key == keyA);
    CHECK(out.bit_count == 24);
    CHECK(out.te_us == 800);
    CHECK(out.repeats == 1);

    w_jitter(&w, &wj);
    CHECK(dec(&wj, 0, &out));
    CHECK(strcmp(out.protocol, "Marantec24") == 0);
    CHECK(out.key == keyA);

    w_reset(&w);
    add_marantec24(&w, keyA, 8); /* every other frame decodes (gap re-arm) */
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyA);
    CHECK(out.repeats == 4);

    w_reset(&w);
    add_marantec24(&w, keyB, 1);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyB);
    CHECK(out.key != keyA);

    /* wrong leading gap (too short) */
    w_reset(&w);
    w_emit(&w, 0, 9000);
    add_m24_frame(&w, keyA);
    w_emit(&w, 0, 14400);
    CHECK(!dec(&w, 0, &out));

    /* truncated: 12 bits only */
    w_reset(&w);
    w_emit(&w, 0, 14400);
    for(int i = 23; i >= 12; i--) {
        if((keyA >> i) & 1u) {
            w_emit(&w, 1, 800);
            w_emit(&w, 0, 3200);
        } else {
            w_emit(&w, 1, 1600);
            w_emit(&w, 0, 2400);
        }
    }
    w_emit(&w, 0, 14400);
    CHECK(!dec(&w, 0, &out));

    /* parity flip: skip the idle LOW, start on high */
    w_reset(&w);
    add_marantec24(&w, keyA, 3);
    CHECK(dec(&w, 1, &out));
    CHECK(strcmp(out.protocol, "Marantec24") == 0);
    CHECK(out.key == keyA);
}

static void test_hormann(void) {
    const uint64_t keyA = 0xFF1234567C3ULL;
    const uint64_t keyB = 0xFFABCDEF0C3ULL;
    wave_t w, wj;
    triada_proto_extra_t out;

    w_reset(&w);
    add_hormann(&w, keyA, 2);
    CHECK(dec(&w, 0, &out));
    CHECK(out.valid);
    CHECK(strcmp(out.protocol, "Hormann HSM") == 0);
    CHECK(out.key == keyA);
    CHECK(out.bit_count == 44);
    CHECK(out.te_us == 500);
    CHECK(out.repeats == 1);

    w_jitter(&w, &wj);
    CHECK(dec(&wj, 0, &out));
    CHECK(strcmp(out.protocol, "Hormann HSM") == 0);
    CHECK(out.key == keyA);

    w_reset(&w);
    add_hormann(&w, keyA, 5);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyA);
    CHECK(out.repeats == 4);

    w_reset(&w);
    add_hormann(&w, keyB, 2);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == keyB);
    CHECK(out.key != keyA);

    /* pattern mismatch (low two bits must be 11) */
    w_reset(&w);
    add_hormann(&w, 0xFF1234567C0ULL, 3);
    CHECK(!dec(&w, 0, &out));

    /* truncated: only 30 bits before next header */
    w_reset(&w);
    w_emit(&w, 1, 12000);
    w_emit(&w, 0, 500);
    for(int i = 43; i >= 14; i--) {
        if((keyA >> i) & 1u) {
            w_emit(&w, 1, 1000);
            w_emit(&w, 0, 500);
        } else {
            w_emit(&w, 1, 500);
            w_emit(&w, 0, 1000);
        }
    }
    add_hormann_frame(&w, keyA);
    CHECK(!dec(&w, 0, &out));

    /* parity flip: starts on header HIGH; next header (state reset) works */
    w_reset(&w);
    add_hormann(&w, keyA, 3);
    CHECK(dec(&w, 1, &out));
    CHECK(strcmp(out.protocol, "Hormann HSM") == 0);
    CHECK(out.key == keyA);
}

static void test_chamberlain(void) {
    const uint64_t key7 = 0x5AULL;
    const uint64_t key8 = 0xA8ULL;
    const uint64_t key8out = 0xA8ULL; /* bit2 already zero */
    const uint64_t key9 = 0x1A5ULL;
    wave_t w, wj;
    triada_proto_extra_t out;

    w_reset(&w);
    add_chamb_frame(&w, key7, 7);
    w_emit(&w, 0, 10000);
    CHECK(dec(&w, 0, &out));
    CHECK(out.valid);
    CHECK(strcmp(out.protocol, "Cham_Code") == 0);
    CHECK(out.key == key7);
    CHECK(out.bit_count == 7);
    CHECK(out.te_us == 1000);
    CHECK(out.repeats == 1);

    w_jitter(&w, &wj);
    CHECK(dec(&wj, 0, &out));
    CHECK(strcmp(out.protocol, "Cham_Code") == 0);
    CHECK(out.key == key7);

    /* repeated frames: each header closes the previous frame */
    w_reset(&w);
    add_chamb_frame(&w, key7, 7);
    add_chamb_frame(&w, key7, 7);
    add_chamb_frame(&w, key7, 7);
    add_chamb_frame(&w, key7, 7);
    add_chamb_frame(&w, key7, 7);
    w_emit(&w, 0, 10000);
    CHECK(dec(&w, 0, &out));
    CHECK(out.key == key7);
    CHECK(out.repeats == 3);

    w_reset(&w);
    add_chamb_frame(&w, key8, 8);
    w_emit(&w, 0, 10000);
    CHECK(dec(&w, 0, &out));
    CHECK(strcmp(out.protocol, "Cham_Code") == 0);
    CHECK(out.bit_count == 8);
    CHECK(out.key == key8out);

    /* 8-bit code: bit 2 is ignored by the protocol (DIP 6 not used) */
    w_reset(&w);
    add_chamb_frame(&w, 0xACULL, 8);
    w_emit(&w, 0, 10000);
    CHECK(dec(&w, 0, &out));
    CHECK(out.bit_count == 8);
    CHECK(out.key == 0xA8ULL);

    w_reset(&w);
    add_chamb_frame(&w, key9, 9);
    w_emit(&w, 0, 10000);
    CHECK(dec(&w, 0, &out));
    CHECK(strcmp(out.protocol, "Cham_Code") == 0);
    CHECK(out.bit_count == 9);
    CHECK(out.key == key9);

    w_reset(&w);
    add_chamb_frame(&w, key9, 9);
    w_jitter(&w, &wj);
    CHECK(dec(&wj, 0, &out));
    CHECK(out.key == key9);

    /* wrong header length (too short) */
    w_reset(&w);
    w_emit(&w, 0, 20000);
    {
        /* reuse frame body without its header: too hard; build garbage instead */
        w_emit(&w, 1, 1000);
        w_emit(&w, 0, 3000);
        w_emit(&w, 1, 1000);
        w_emit(&w, 0, 10000);
    }
    CHECK(!dec(&w, 0, &out));

    /* truncated frame: header + start + 4 stop nibbles only */
    w_reset(&w);
    w_emit(&w, 0, 39000);
    w_emit(&w, 1, 1000);
    for(int i = 0; i < 4; i++) {
        w_emit(&w, 0, 3000);
        w_emit(&w, 1, 1000);
    }
    w_emit(&w, 0, 10000);
    CHECK(!dec(&w, 0, &out));
}

static void test_rejects_and_api(void) {
    wave_t w;
    triada_proto_extra_t out;
    const uint16_t tiny[8] = {15000, 430, 870, 430, 870, 430, 870, 430};

    w_reset(&w);
    w_idle(&w);
    for(int i = 0; i < 300; i++) w_emit(&w, (uint8_t)(i & 1), 500u + (uint32_t)((i * 173u) % 900u));
    CHECK(!dec(&w, 0, &out));

    CHECK(!triada_proto_g3_analyze(NULL, 10, 0, &out));
    CHECK(!triada_proto_g3_analyze(tiny, 0, 0, &out));
    CHECK(!triada_proto_g3_analyze(tiny, 1, 0, &out));
    CHECK(!triada_proto_g3_analyze(tiny, 8, 0, NULL));
    memset(&out, 0xAA, sizeof(out));
    CHECK(!triada_proto_g3_analyze(tiny, 3, 0, &out));
    CHECK(!out.valid);
    CHECK(out.protocol[0] == '\0');

    /* 49-bit key mask: bits above bit_count are masked off */
    w_reset(&w);
    add_marantec(&w, 0x1300710DF869FULL);
    CHECK(dec(&w, 0, &out));
    CHECK((out.key >> 49) == 0);
}

int main(void) {
    test_marantec();
    test_marantec24();
    test_hormann();
    test_chamberlain();
    test_rejects_and_api();
    printf("triada_proto_g3 tests: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
