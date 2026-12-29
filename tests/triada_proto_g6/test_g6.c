/* test_g6.c - host tests for triada_proto_g6 (Somfy Telis / Somfy Keytis /
 * Nice FloR-S) on MSVC, pure C11.
 *
 * Synthetic on-air frames follow the timing/bit layout of Momentum's
 * encoder get_upload() for each protocol:
 *   Somfy Telis : [hw sync 2..7 x (H 2560 / L 2560)][H 4550][L 640]
 *                 + 56 IEEE-Manchester half-bits of 640 us (1 = L,H;
 *                 0 = H,L; adjacent equal halves merge) + LOW gap 30415.
 *   Somfy Keytis: same, 12/6 sync pairs, 56 data bits + 24 seed bits,
 *                 inter-frame LOW 1920 (final gap 30415).
 *   Nice FloR-S : [LOW header 18500][H 1500][L 1500] + 52 PWM bits
 *                 (1 = H 1000 / L 500, 0 = H 500 / L 1000) + [H 1500 stop],
 *                 optional 20 extra bits for the 72-bit "Nice One" parcel.
 * Frame words use the decoder-compatible button/checksum relation, so the
 * synthetic frames are exactly what the reference decoder accepts. */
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

static uint32_t g_rng = 0xC0FFEE1u;
static uint32_t rnd(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

/* ------------------------------------------------------------------ */
/* Capture builder: element i has level g_fl XOR (i & 1), 1 = HIGH      */
/* ------------------------------------------------------------------ */

#define CAP_MAX 8192
static uint16_t g_cap[CAP_MAX];
static size_t g_n;
static uint8_t g_fl;

static uint8_t cap_level(size_t idx) {
    return (uint8_t)(g_fl ^ (uint8_t)(idx & 1u));
}

static void cap_start(uint8_t fl) {
    g_n = 0u;
    g_fl = fl;
}

static void cap_put(uint16_t dur) {
    if(g_n >= CAP_MAX) {
        printf("FAIL capture overflow\n");
        g_failed++;
        return;
    }
    if(g_n > 0u) {
        uint8_t want = (uint8_t)(cap_level(g_n - 1u) ^ 1u);
        if(cap_level(g_n) != want) {
            printf("FAIL capture alternation bug at %zu\n", g_n);
            g_failed++;
        }
    }
    g_cap[g_n++] = dur;
}

static uint8_t cap_last(void) {
    return cap_level(g_n - 1u);
}

/* replace every element equal to 'from' (used to corrupt one header kind) */
static void cap_replace(uint16_t from, uint16_t to) {
    for(size_t i = 0; i < g_n; i++) {
        if(g_cap[i] == from) g_cap[i] = to;
    }
}

/* per-element +-pct percent jitter */
static void cap_jitter(int pct) {
    for(size_t i = 0; i < g_n; i++) {
        int32_t delta = (int32_t)(rnd() % (uint32_t)(2 * pct + 1)) - pct;
        int32_t v = ((int32_t)g_cap[i] * (100 + delta)) / 100;
        if(v < 1) v = 1;
        g_cap[i] = (uint16_t)v;
    }
}

static bool do_analyze(triada_proto_extra_t* out) {
    memset(out, 0, sizeof(*out));
    return triada_proto_g6_analyze(g_cap, g_n, g_fl, out);
}

/* ------------------------------------------------------------------ */
/* Somfy Manchester emission (encoder-exact merge behaviour)            */
/* ------------------------------------------------------------------ */

static void cap_somfy_bits(uint64_t data, int nbits, uint16_t te) {
    for(int i = nbits; i > 0; i--) {
        int bit = (int)((data >> (unsigned)(i - 1)) & 1u);
        uint8_t last = cap_last();
        if(bit != 0) {
            if(last == 0u) {
                g_cap[g_n - 1u] = (uint16_t)(g_cap[g_n - 1u] * 2u); /* 00 */
                cap_put(te);                                        /* 1  */
            } else {
                cap_put(te); /* 0 */
                cap_put(te); /* 1 */
            }
        } else {
            if(last == 1u) {
                g_cap[g_n - 1u] = (uint16_t)(g_cap[g_n - 1u] * 2u); /* 11 */
                cap_put(te);                                        /* 0  */
            } else {
                cap_put(te); /* 1 */
                cap_put(te); /* 0 */
            }
        }
    }
}

/* LOW gap appended/merged like the encoder's inter-frame silence */
static void cap_gap_low(uint32_t gap) {
    if(cap_last() == 1u) {
        cap_put((uint16_t)gap);
    } else {
        g_cap[g_n - 1u] = (uint16_t)(g_cap[g_n - 1u] + gap);
    }
}

/* ------------------------------------------------------------------ */
/* Frame words (decoder-compatible button/checksum relation)            */
/* ------------------------------------------------------------------ */

/* XOR of the 10 nibbles of 5 bytes */
static uint8_t nib_xor5(const uint8_t* p) {
    uint8_t x = 0u;
    for(int k = 0; k < 5; k++) {
        x = (uint8_t)(x ^ (uint8_t)(p[k] & 0x0Fu) ^ (uint8_t)(p[k] >> 4));
    }
    return x;
}

static uint64_t somfy_pack(const uint8_t* f, int n) {
    uint64_t data = 0;
    for(int i = 0; i < n; i++) data = (data << 8) | f[i];
    return data;
}

/* Somfy Telis 56-bit on-air word. Empirically (exact Momentum crc code):
 * the decoder accepts when the checksum nibble (f1 & 0xF, bits 40..43 of the
 * de-chained word) equals the XOR of all other non-masked nibbles - exactly
 * the gen_data() checksum formula, which is applied here. break_relation
 * corrupts the checksum nibble so the CRC check must reject. */
static uint64_t telis_frame(uint16_t cnt, uint32_t serial, int break_relation) {
    uint8_t f[7];
    f[0] = 0xA7u;
    f[2] = (uint8_t)(cnt >> 8);
    f[3] = (uint8_t)(cnt & 0xFFu);
    f[4] = (uint8_t)(serial >> 16);
    f[5] = (uint8_t)((serial >> 8) & 0xFFu);
    f[6] = (uint8_t)(serial & 0xFFu);
    uint8_t btn = (uint8_t)(nib_xor5(&f[2]) ^ (uint8_t)(f[0] & 0x0Fu));
    f[1] = (uint8_t)(btn << 4);
    uint8_t cs = 0u;
    for(int i = 0; i < 7; i++) cs = (uint8_t)(cs ^ (uint8_t)(f[i] ^ (f[i] >> 4)));
    f[1] = (uint8_t)(f[1] | (uint8_t)(cs & 0x0Fu));
    if(break_relation) f[1] = (uint8_t)(f[1] ^ 0x01u); /* corrupt the checksum nibble */
    for(int i = 1; i < 7; i++) f[i] = (uint8_t)(f[i] ^ f[i - 1]);
    return somfy_pack(f, 7);
}

/* Somfy Keytis: 56-bit data word + 24-bit seed; checksum per gen_data(). */
static void keytis_frame(uint16_t cnt, uint32_t serial, uint64_t* data56, uint64_t* seed24) {
    uint8_t f[10];
    f[2] = (uint8_t)(cnt >> 8);
    f[3] = (uint8_t)(cnt & 0xFFu);
    f[4] = (uint8_t)(serial >> 16);
    f[5] = (uint8_t)((serial >> 8) & 0xFFu);
    f[6] = (uint8_t)(serial & 0xFFu);
    f[7] = 0xC4u;
    f[8] = 0x00u;
    f[9] = 0x19u;
    uint8_t btn = (uint8_t)(nib_xor5(&f[2]) ^ 0x0Fu);
    f[0] = (uint8_t)(0xA0u | btn);
    f[1] = 0xF0u;
    uint8_t cs = 0u;
    for(int i = 0; i < 7; i++) cs = (uint8_t)(cs ^ (uint8_t)(f[i] ^ (f[i] >> 4)));
    f[1] = (uint8_t)(f[1] | (uint8_t)(cs & 0x0Fu));
    for(int i = 1; i < 7; i++) f[i] = (uint8_t)(f[i] ^ f[i - 1]);
    *data56 = somfy_pack(f, 7);
    uint64_t seed = 0;
    for(int i = 7; i < 10; i++) seed = (seed << 8) | f[i];
    *seed24 = seed;
}

/* ------------------------------------------------------------------ */
/* Protocol capture builders (encoder get_upload() layouts)             */
/* ------------------------------------------------------------------ */

static void cap_telis_parcel(uint64_t data, int sync_pairs) {
    for(int i = 0; i < sync_pairs; i++) {
        cap_put(2560);
        cap_put(2560);
    }
    cap_put(4550); /* software sync HIGH 7*te */
    cap_put(640);  /* software sync LOW 1*te  */
    cap_somfy_bits(data, 56, 640);
    cap_gap_low(30415u); /* inter-frame silence */
}

static void cap_telis_burst(uint64_t data, int parcels, uint8_t fl) {
    cap_start(fl);
    if(fl == 0u) cap_put(30000); /* leading idle LOW */
    for(int p = 0; p < parcels; p++) {
        cap_telis_parcel(data, (p == 0) ? 2 : 7); /* 2 initial / 7 retrans pairs */
    }
}

static void cap_keytis_parcel(uint64_t data, uint64_t seed, int sync_pairs, int final) {
    for(int i = 0; i < sync_pairs; i++) {
        cap_put(2560);
        cap_put(2560);
    }
    cap_put(4550);
    cap_put(640);
    cap_somfy_bits(data, 56, 640);
    cap_somfy_bits(seed, 24, 640);
    cap_gap_low(1920u); /* te_short * 3 */
    if(final != 0) {
        g_cap[g_n - 1u] = (uint16_t)(g_cap[g_n - 1u] + (30415u - 1920u));
    }
}

static void cap_keytis_burst(uint64_t data, uint64_t seed, int parcels, uint8_t fl) {
    cap_start(fl);
    if(fl == 0u) cap_put(30000);
    for(int p = 0; p < parcels; p++) {
        cap_keytis_parcel(data, seed, (p == 0) ? 12 : 6, (p == parcels - 1) ? 1 : 0);
    }
}

static void cap_flor_bits(uint64_t data, int nbits) {
    for(int i = nbits; i > 0; i--) {
        if(((data >> (unsigned)(i - 1)) & 1u) != 0u) {
            cap_put(1000); /* HIGH te_long  */
            cap_put(500);  /* LOW  te_short */
        } else {
            cap_put(500);  /* HIGH te_short */
            cap_put(1000); /* LOW  te_long  */
        }
    }
}

static void cap_flor_parcel(uint64_t data52, int has_tail, uint64_t tail20, int header) {
    if(header != 0) cap_put(18500); /* LOW header 37*te */
    cap_put(1500);                  /* start bit HIGH 3*te */
    cap_put(1500);                  /* start bit LOW 3*te  */
    cap_flor_bits(data52, 52);
    if(has_tail != 0) cap_flor_bits(tail20, 20);
    cap_put(1500); /* stop bit HIGH 3*te */
}

static void cap_flor_burst(uint64_t data52, int parcels, uint8_t fl) {
    cap_start(fl);
    if(fl == 0u) {
        cap_put(25000); /* idle + header merged into one LOW pulse */
    } else {
        cap_put(2000); /* junk HIGH so the list starts with a HIGH pulse */
    }
    for(int p = 0; p < parcels; p++) {
        cap_flor_parcel(data52, 0, 0, (p == 0 && fl == 0u) ? 0 : 1);
    }
}

/* ------------------------------------------------------------------ */
/* Tests                                                                */
/* ------------------------------------------------------------------ */

static void test_telis_basic(void) {
    uint64_t d1 = telis_frame(0x1234u, 0x121300u, 0);
    cap_telis_burst(d1, 3, 0);
    triada_proto_extra_t r;
    bool ok = do_analyze(&r);
    printf("telis: n=%u ok=%d %s key=%012llX bits=%u te=%u rep=%u sync=%u\n", (unsigned)g_n,
           (int)ok, r.protocol, (unsigned long long)r.key, (unsigned)r.bit_count,
           (unsigned)r.te_us, (unsigned)r.repeats, (unsigned)r.sync_ratio);
    CHECK(ok);
    CHECK(r.valid);
    CHECK(strcmp(r.protocol, "Somfy Telis") == 0);
    CHECK(r.bit_count == 56u);
    CHECK(r.te_us == 640u);
    CHECK(r.key == d1);
    CHECK(r.repeats == 3u);
    CHECK(r.sync_ratio == 4u);
}

static void test_telis_polarity(void) {
    uint64_t d1 = telis_frame(0x1111u, 0x222222u, 0);
    /* capture starts with a HIGH pulse (no leading idle LOW), first_level=1 */
    cap_telis_burst(d1, 1, 1);
    triada_proto_extra_t r;
    bool ok = do_analyze(&r);
    printf("telis fl=1: ok=%d key=%012llX rep=%u\n", (int)ok, (unsigned long long)r.key,
           (unsigned)r.repeats);
    CHECK(ok);
    CHECK(r.valid);
    CHECK(strcmp(r.protocol, "Somfy Telis") == 0);
    CHECK(r.bit_count == 56u);
    CHECK(r.te_us == 640u);
    CHECK(r.key == d1);
    CHECK(r.repeats == 1u);
}

static void test_telis_jitter(void) {
    uint64_t d1 = telis_frame(0x0A0Bu, 0x0C0D00u, 0);
    triada_proto_extra_t r;
    /* +-15% on a 3-parcel burst */
    cap_telis_burst(d1, 3, 0);
    g_rng = 0x51DE10u;
    cap_jitter(15);
    bool ok = do_analyze(&r);
    printf("telis jitter15: ok=%d key=%012llX rep=%u\n", (int)ok, (unsigned long long)r.key,
           (unsigned)r.repeats);
    CHECK(ok);
    CHECK(strcmp(r.protocol, "Somfy Telis") == 0);
    CHECK(r.key == d1);
    CHECK(r.repeats == 3u);
    /* +-10% on a single parcel, other polarity */
    cap_telis_burst(d1, 1, 1);
    g_rng = 0x51DE11u;
    cap_jitter(10);
    ok = do_analyze(&r);
    CHECK(ok);
    CHECK(r.valid);
    CHECK(r.key == d1);
    CHECK(r.repeats == 1u);
}

static void test_telis_keys(void) {
    uint64_t d1 = telis_frame(0x1234u, 0x121300u, 0);
    uint64_t d2 = telis_frame(0x5678u, 0xABCDEFu, 0);
    CHECK(d1 != d2);
    triada_proto_extra_t r;
    cap_telis_burst(d2, 2, 0);
    bool ok = do_analyze(&r);
    CHECK(ok);
    CHECK(r.key == d2);
    CHECK(r.repeats == 2u);
    /* mixed burst: 3 x d1 then 2 x d2 - first key wins, repeats count it */
    cap_telis_burst(d1, 3, 0);
    for(int p = 0; p < 2; p++) cap_telis_parcel(d2, 7);
    ok = do_analyze(&r);
    CHECK(ok);
    CHECK(r.key == d1);
    CHECK(r.repeats == 3u);
}

static void cap_telis_partial(uint64_t data, int nbits) {
    cap_start(0);
    cap_put(30000);
    for(int i = 0; i < 2; i++) {
        cap_put(2560);
        cap_put(2560);
    }
    cap_put(4550);
    cap_put(640);
    cap_somfy_bits(data, nbits, 640);
    cap_gap_low(30415u);
}

static void test_telis_rejects(void) {
    triada_proto_extra_t r;
    /* broken checksum relation: decoder CRC check must reject every parcel */
    uint64_t db = telis_frame(0x1234u, 0x121300u, 0) ^ 1u; /* flip LSB -> CRC mismatch */
    cap_telis_burst(db, 3, 0);
    CHECK(!do_analyze(&r));
    CHECK(!r.valid);
    /* corrupted software sync header */
    uint64_t d1 = telis_frame(0x1234u, 0x121300u, 0);
    cap_telis_burst(d1, 1, 1);
    cap_replace(4550, 7000);
    CHECK(!do_analyze(&r));
    /* truncated data + frame gap: too few bits */
    cap_telis_partial(d1, 10);
    CHECK(!do_analyze(&r));
    /* 50 bits is still under the 56-bit minimum */
    cap_telis_partial(d1, 50);
    CHECK(!do_analyze(&r));
    /* 15 bits (well under minimum) */
    cap_telis_partial(d1, 15);
    CHECK(!do_analyze(&r));
}

static void test_keytis_basic(void) {
    uint64_t kd1, s1;
    keytis_frame(0x002Fu, 0x37D3CDu, &kd1, &s1);
    cap_keytis_burst(kd1, s1, 3, 0);
    triada_proto_extra_t r;
    bool ok = do_analyze(&r);
    printf("keytis: n=%u ok=%d %s key=%012llX bits=%u te=%u rep=%u sync=%u\n", (unsigned)g_n,
           (int)ok, r.protocol, (unsigned long long)r.key, (unsigned)r.bit_count,
           (unsigned)r.te_us, (unsigned)r.repeats, (unsigned)r.sync_ratio);
    CHECK(ok);
    CHECK(r.valid);
    CHECK(strcmp(r.protocol, "Somfy Keytis") == 0);
    CHECK(r.bit_count == 80u);
    CHECK(r.te_us == 640u);
    CHECK(r.key == kd1);
    CHECK(r.repeats == 3u);
    CHECK(r.sync_ratio == 4u);
}

static void test_keytis_polarity(void) {
    uint64_t kd1, s1;
    keytis_frame(0x0102u, 0x030405u, &kd1, &s1);
    cap_keytis_burst(kd1, s1, 1, 1);
    triada_proto_extra_t r;
    bool ok = do_analyze(&r);
    printf("keytis fl=1: ok=%d key=%012llX rep=%u\n", (int)ok, (unsigned long long)r.key,
           (unsigned)r.repeats);
    CHECK(ok);
    CHECK(r.valid);
    CHECK(strcmp(r.protocol, "Somfy Keytis") == 0);
    CHECK(r.bit_count == 80u);
    CHECK(r.key == kd1);
    CHECK(r.repeats == 1u);
}

static void test_keytis_jitter(void) {
    uint64_t kd1, s1;
    keytis_frame(0x0A0Bu, 0x0C0D0Eu, &kd1, &s1);
    cap_keytis_burst(kd1, s1, 2, 0);
    g_rng = 0x51DE20u;
    cap_jitter(15);
    triada_proto_extra_t r;
    bool ok = do_analyze(&r);
    printf("keytis jitter15: ok=%d key=%012llX rep=%u\n", (int)ok, (unsigned long long)r.key,
           (unsigned)r.repeats);
    CHECK(ok);
    CHECK(strcmp(r.protocol, "Somfy Keytis") == 0);
    CHECK(r.key == kd1);
    CHECK(r.repeats == 2u);
}

static void test_keytis_keys(void) {
    uint64_t ka, sa, kb, sb;
    keytis_frame(0x002Fu, 0x37D3CDu, &ka, &sa);
    keytis_frame(0x0400u, 0x5A3C7Eu, &kb, &sb);
    CHECK(ka != kb);
    cap_keytis_burst(kb, sb, 2, 0);
    triada_proto_extra_t r;
    bool ok = do_analyze(&r);
    CHECK(ok);
    CHECK(r.key == kb);
    CHECK(r.repeats == 2u);
}

static void cap_keytis_partial(uint64_t data, int n_data_bits, uint64_t seed, int n_seed_bits) {
    cap_start(0);
    cap_put(30000);
    for(int i = 0; i < 12; i++) {
        cap_put(2560);
        cap_put(2560);
    }
    cap_put(4550);
    cap_put(640);
    cap_somfy_bits(data, n_data_bits, 640);
    cap_somfy_bits(seed, n_seed_bits, 640);
    cap_gap_low(30415u);
}

static void test_keytis_rejects(void) {
    triada_proto_extra_t r;
    uint64_t kd1, s1;
    keytis_frame(0x002Fu, 0x37D3CDu, &kd1, &s1);
    /* corrupted software sync header */
    cap_keytis_burst(kd1, s1, 1, 1);
    cap_replace(4550, 7000);
    CHECK(!do_analyze(&r));
    /* truncated: 30 bits then frame gap */
    cap_keytis_partial(kd1, 30, 0, 0);
    CHECK(!do_analyze(&r));
    /* 76 bits: full data + 20 seed bits, still under the 80-bit minimum */
    cap_keytis_partial(kd1, 56, s1 >> 4, 20);
    CHECK(!do_analyze(&r));
    CHECK(!do_analyze(&r)); /* repeat call stays rejected, out stays cleared */
}

static void test_flor_basic(void) {
    const uint64_t f1 = 0x1C5783607F7B3ull;
    cap_flor_burst(f1, 3, 0);
    triada_proto_extra_t r;
    bool ok = do_analyze(&r);
    printf("flor: n=%u ok=%d %s key=%013llX bits=%u te=%u rep=%u sync=%u\n", (unsigned)g_n,
           (int)ok, r.protocol, (unsigned long long)r.key, (unsigned)r.bit_count,
           (unsigned)r.te_us, (unsigned)r.repeats, (unsigned)r.sync_ratio);
    CHECK(ok);
    CHECK(r.valid);
    CHECK(strcmp(r.protocol, "Nice FloR-S") == 0);
    CHECK(r.bit_count == 52u);
    CHECK(r.te_us == 500u);
    CHECK(r.key == f1);
    CHECK(r.repeats == 3u);
    CHECK(r.sync_ratio == 38u);
}

static void test_flor_polarity(void) {
    const uint64_t f1 = 0x1C5783607F7B3ull;
    cap_flor_burst(f1, 1, 1);
    triada_proto_extra_t r;
    bool ok = do_analyze(&r);
    printf("flor fl=1: ok=%d key=%013llX rep=%u\n", (int)ok, (unsigned long long)r.key,
           (unsigned)r.repeats);
    CHECK(ok);
    CHECK(r.valid);
    CHECK(strcmp(r.protocol, "Nice FloR-S") == 0);
    CHECK(r.bit_count == 52u);
    CHECK(r.te_us == 500u);
    CHECK(r.key == f1);
    CHECK(r.repeats == 1u);
}

static void test_flor_jitter(void) {
    const uint64_t f1 = 0x1C5783607F7B3ull;
    triada_proto_extra_t r;
    cap_flor_burst(f1, 2, 0);
    g_rng = 0x51DE30u;
    cap_jitter(15);
    bool ok = do_analyze(&r);
    printf("flor jitter15: ok=%d key=%013llX rep=%u\n", (int)ok, (unsigned long long)r.key,
           (unsigned)r.repeats);
    CHECK(ok);
    CHECK(strcmp(r.protocol, "Nice FloR-S") == 0);
    CHECK(r.key == f1);
    CHECK(r.repeats == 2u);
    cap_flor_burst(f1, 1, 1);
    g_rng = 0x51DE31u;
    cap_jitter(10);
    ok = do_analyze(&r);
    CHECK(ok);
    CHECK(r.key == f1);
    CHECK(r.repeats == 1u);
}

static void test_flor_keys(void) {
    const uint64_t f2 = 0x0123456789ABCull;
    cap_flor_burst(f2, 2, 0);
    triada_proto_extra_t r;
    bool ok = do_analyze(&r);
    CHECK(ok);
    CHECK(r.key == f2);
    CHECK(r.repeats == 2u);
    CHECK(r.bit_count == 52u);
}

static void test_flor_nice_one(void) {
    const uint64_t f1 = 0x1C5783607F7B3ull;
    const uint64_t tail = 0x899D6ull; /* 20 extra bits (Nice One parcel) */
    cap_start(0);
    cap_put(25000);
    cap_flor_parcel(f1, 1, tail, 0);
    cap_flor_parcel(f1, 1, tail, 1);
    triada_proto_extra_t r;
    bool ok = do_analyze(&r);
    printf("flor one: ok=%d %s key=%013llX bits=%u rep=%u\n", (int)ok, r.protocol,
           (unsigned long long)r.key, (unsigned)r.bit_count, (unsigned)r.repeats);
    CHECK(ok);
    CHECK(strcmp(r.protocol, "Nice FloR-S") == 0);
    CHECK(r.bit_count == 72u);
    CHECK(r.key == f1); /* generic.data = first 52 bits, like the reference */
    CHECK(r.repeats == 2u);
}

static void test_flor_16_parcels(void) {
    /* encoder-faithful 16-parcel burst: P1 nibble changes per parcel, so all
     * keys differ; the first parcel's key is reported with repeats = 1 */
    const uint64_t f1 = 0x1C5783607F7B3ull;
    cap_start(0);
    cap_put(25000);
    for(int i = 0; i < 16; i++) {
        uint64_t key = f1 ^ ((uint64_t)(unsigned)i << 44);
        cap_flor_parcel(key, 0, 0, (i == 0) ? 0 : 1);
    }
    triada_proto_extra_t r;
    bool ok = do_analyze(&r);
    CHECK(ok);
    CHECK(strcmp(r.protocol, "Nice FloR-S") == 0);
    CHECK(r.key == f1);
    CHECK(r.repeats == 1u);
    CHECK(r.bit_count == 52u);
}

static void test_flor_rejects(void) {
    triada_proto_extra_t r;
    const uint64_t f1 = 0x1C5783607F7B3ull;
    /* header outside the 38*te window */
    cap_start(1);
    cap_put(2000);
    cap_flor_parcel(f1, 0, 0, 1);
    cap_replace(18500, 40000);
    CHECK(!do_analyze(&r));
    CHECK(!r.valid);
    /* truncated after 10 data bits: no stop bit */
    cap_start(0);
    cap_put(25000);
    cap_put(1500);
    cap_put(1500);
    cap_flor_bits(f1, 10);
    CHECK(!do_analyze(&r));
    /* cut right after the header */
    cap_start(0);
    cap_put(25000);
    CHECK(!do_analyze(&r));
    /* only 20 bits before the stop bit: under the 52-bit minimum */
    cap_start(0);
    cap_put(25000);
    cap_put(1500);
    cap_put(1500);
    cap_flor_bits(f1, 20);
    cap_put(1500);
    CHECK(!do_analyze(&r));
}

static void test_priority(void) {
    /* Telis frames first in the group order, even when FloR-S parcels follow */
    uint64_t d1 = telis_frame(0x1234u, 0x121300u, 0);
    const uint64_t f1 = 0x1C5783607F7B3ull;
    cap_telis_burst(d1, 1, 0);
    cap_put(2000); /* separator HIGH (outside the Somfy sync windows' follow-up) */
    cap_flor_parcel(f1, 0, 0, 1);
    cap_flor_parcel(f1, 0, 0, 1);
    triada_proto_extra_t r;
    bool ok = do_analyze(&r);
    printf("priority: ok=%d %s key=%012llX\n", (int)ok, r.protocol, (unsigned long long)r.key);
    CHECK(ok);
    CHECK(strcmp(r.protocol, "Somfy Telis") == 0);
    CHECK(r.key == d1);
    CHECK(r.bit_count == 56u);
}

static void test_edges(void) {
    triada_proto_extra_t r;
    uint64_t d1 = telis_frame(0x1234u, 0x121300u, 0);
    cap_telis_burst(d1, 1, 0);
    CHECK(!triada_proto_g6_analyze(g_cap, 0, 0, &r));
    CHECK(!r.valid && r.protocol[0] == '\0'); /* *out cleared at entry */
    CHECK(!triada_proto_g6_analyze(g_cap, 1, 0, &r));
    CHECK(!triada_proto_g6_analyze(g_cap, 5, 0, &r));
    CHECK(!triada_proto_g6_analyze(NULL, 100, 0, &r));
    CHECK(!triada_proto_g6_analyze(g_cap, g_n, 0, NULL)); /* out == NULL is safe */
    /* every proper prefix of the capture must be rejected: the only complete
     * frame here is the full capture (the Somfy frame ends on the merged
     * inter-frame gap element, so the complete 1-parcel burst is minimal) */
    int all_rejected = 1;
    for(size_t n = 6u; n < g_n; n++) { /* every proper prefix must be rejected */
        if(triada_proto_g6_analyze(g_cap, n, 0, &r)) all_rejected = 0;
    }
    CHECK(all_rejected);
    /* the analyzer keeps no state: the same capture still decodes after all
     * the rejects above */
    bool ok = do_analyze(&r);
    CHECK(ok);
    CHECK(r.key == d1);
    CHECK(strcmp(r.protocol, "Somfy Telis") == 0);
}

static void test_short_fuzz(void) {
    /* random captures shorter than the smallest possible complete frame
     * (6 preamble + 57 merged data elements + gap = 64 for Somfy) must
     * never decode */
    int accepted = 0;
    g_rng = 0x1234567u;
    for(int t = 0; t < 2000; t++) {
        size_t n = rnd() % 62u;
        uint8_t fl = (uint8_t)(t & 1u);
        cap_start(fl);
        for(size_t i = 0; i < n; i++) cap_put((uint16_t)(1u + (rnd() % 65000u)));
        triada_proto_extra_t r;
        if(do_analyze(&r)) accepted++;
    }
    printf("short fuzz: accepted %d / 2000\n", accepted);
    CHECK(accepted == 0);
}

static void test_noise(void) {
    int accepted = 0;
    for(int t = 0; t < 400; t++) {
        g_rng = 0xBEEF0000u + (uint32_t)t;
        size_t n = 100u + (rnd() % 800u);
        uint8_t fl = (uint8_t)(t & 1u);
        cap_start(fl);
        for(size_t i = 0; i < n; i++) cap_put((uint16_t)(1u + (rnd() % 40000u)));
        triada_proto_extra_t r;
        if(do_analyze(&r)) accepted++;
    }
    printf("noise: accepted %d / 400\n", accepted);
    CHECK(accepted == 0);
}

int main(void) {
    test_telis_basic();
    test_telis_polarity();
    test_telis_jitter();
    test_telis_keys();
    test_telis_rejects();
    test_keytis_basic();
    test_keytis_polarity();
    test_keytis_jitter();
    test_keytis_keys();
    test_keytis_rejects();
    test_flor_basic();
    test_flor_polarity();
    test_flor_jitter();
    test_flor_keys();
    test_flor_nice_one();
    test_flor_16_parcels();
    test_flor_rejects();
    test_priority();
    test_edges();
    test_short_fuzz();
    test_noise();
    printf("triada_proto_g6 tests: %d checks, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
