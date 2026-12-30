/*
 * test_ir_core.c - host tests for triada_ir_core.c (MSVC, C11, /W4).
 *
 * Covers: Flipper .ir parsing (parsed + raw + skip of unknown/broken entries),
 * serialization round-trip, exact NEC timing vector, encode->decode
 * round-trips for NEC/NECext/Samsung32/SIRC12/15/20/RC5/RC5X/RC6, jittered
 * NEC decode, RAW fallback and invalid input handling.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../components/triada_ir/include/triada_ir.h"

static int g_fail = 0;

#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            ++g_fail;                                                    \
        }                                                                \
    } while (0)

#define CHECK_EQ_I(a, b)                                                 \
    do {                                                                 \
        long long _x = (long long)(a), _y = (long long)(b);              \
        if (_x != _y) {                                                  \
            printf("FAIL %s:%d: %s == %s (%lld != %lld)\n", __FILE__,    \
                   __LINE__, #a, #b, _x, _y);                            \
            ++g_fail;                                                    \
        }                                                                \
    } while (0)

static bool duty_near(float a, float b) {
    float d = a - b;
    if (d < 0.0f) d = -d;
    return d < 0.001f;
}

static bool signal_equal(const triada_ir_signal_t* a, const triada_ir_signal_t* b) {
    if (strcmp(a->name, b->name) != 0) return false;
    if (a->type != b->type) return false;
    if (strcmp(a->protocol, b->protocol) != 0) return false;
    if (a->address != b->address || a->command != b->command) return false;
    if (a->has_extended != b->has_extended) return false;
    if (a->frequency != b->frequency) return false;
    if (!duty_near(a->duty_cycle, b->duty_cycle)) return false;
    if (a->raw_count != b->raw_count) return false;
    if (a->raw_count > 0 && memcmp(a->raw, b->raw, a->raw_count * sizeof(uint16_t)) != 0)
        return false;
    return true;
}

/* Build a parsed signal with default carrier metadata. */
static void make_parsed(triada_ir_signal_t* sig, const char* name, const char* protocol,
                        uint32_t address, uint32_t command, bool ext) {
    triada_ir_signal_init(sig);
    strcpy(sig->name, name);
    sig->type = TRIADA_IR_TYPE_PARSED;
    strcpy(sig->protocol, protocol);
    sig->address = address;
    sig->command = command;
    sig->has_extended = ext;
}

/* ------------------------------------------------------------------ */
/* Sample .ir file                                                     */
/* ------------------------------------------------------------------ */

static const char* k_sample_ir =
    "Filetype: IR signals file\n"
    "Version: 1\n"
    "#\n"
    "name: Power\n"
    "type: parsed\n"
    "protocol: NEC\n"
    "address: 04 00 00 00\n"
    "command: 08 00 00 00\n"
    "#\n"
    "name: Ext\n"
    "type: parsed\n"
    "protocol: NECext\n"
    "address: 01 04 00 00\n"
    "command: 08 12 00 00\n"
    "#\n"
    "name: RawSignal\n"
    "type: raw\n"
    "frequency: 38000\n"
    "duty_cycle: 0.330000\n"
    "data: 9000 4500 560 560 560 1690 100000\n"
    "#\n"
    "name: SonyVol\n"
    "type: parsed\n"
    "protocol: Sony\n"
    "address: 01 00 00 00\n"
    "command: 15 00 00 00\n"
    "#\n"
    "name: Kaseikyo\n"
    "type: parsed\n"
    "protocol: Kaseikyo\n"
    "address: 01 00 00 00\n"
    "command: 02 00 00 00\n"
    "#\n"
    "name: Broken\n"
    "type: parsed\n"
    "protocol: NEC\n"
    "address: 04 00 00 00\n"
    "#\n"
    "name: Sam\n"
    "type: parsed\n"
    "protocol: Samsung32\n"
    "address: 11 00 00 00\n"
    "command: 22 00 00 00\n"
    "#\n"
    "name: Five\n"
    "type: parsed\n"
    "protocol: RC5\n"
    "address: 05 00 00 00\n"
    "command: 0C 00 00 00\n"
    "#\n"
    "name: Six\n"
    "type: parsed\n"
    "protocol: RC6\n"
    "address: 34 00 00 00\n"
    "command: 21 00 00 00\n"; /* no trailing newline on purpose */

static void test_parse_sample(void) {
    triada_ir_signal_t sig[16];
    for (size_t i = 0; i < 16; ++i) triada_ir_signal_init(&sig[i]);
    size_t skipped = 999;
    size_t n = triada_ir_file_parse_ex(k_sample_ir, strlen(k_sample_ir), sig, 16, &skipped);

    /* 9 entries in the sample: 2 skipped (unknown protocol, missing command) */
    CHECK_EQ_I(n, 7);
    CHECK_EQ_I(skipped, 2);

    CHECK(strcmp(sig[0].name, "Power") == 0);
    CHECK(sig[0].type == TRIADA_IR_TYPE_PARSED);
    CHECK(strcmp(sig[0].protocol, "NEC") == 0);
    CHECK_EQ_I(sig[0].address, 0x04);
    CHECK_EQ_I(sig[0].command, 0x08);
    CHECK(!sig[0].has_extended);
    CHECK(sig[0].raw == NULL);

    CHECK(strcmp(sig[1].protocol, "NECext") == 0);
    CHECK_EQ_I(sig[1].address, 0x0401);
    CHECK_EQ_I(sig[1].command, 0x1208);
    CHECK(sig[1].has_extended);

    CHECK(sig[2].type == TRIADA_IR_TYPE_RAW);
    CHECK(strcmp(sig[2].protocol, "RAW") == 0);
    CHECK_EQ_I(sig[2].raw_count, 7);
    CHECK_EQ_I(sig[2].frequency, 38000);
    CHECK(duty_near(sig[2].duty_cycle, 0.33f));
    CHECK_EQ_I(sig[2].raw[0], 9000);
    CHECK_EQ_I(sig[2].raw[6], 65535); /* 100000 clamped to uint16 range */

    /* "Sony" alias -> canonical "SIRC" */
    CHECK(strcmp(sig[3].protocol, "SIRC") == 0);
    CHECK_EQ_I(sig[3].address, 0x01);
    CHECK_EQ_I(sig[3].command, 0x15);

    CHECK(strcmp(sig[4].protocol, "Samsung32") == 0);
    CHECK(strcmp(sig[5].protocol, "RC5") == 0);
    CHECK(strcmp(sig[6].protocol, "RC6") == 0);
    CHECK(strcmp(sig[6].name, "Six") == 0);

    for (size_t i = 0; i < n; ++i) triada_ir_signal_free(&sig[i]);

    /* max limit: only the first entries are stored */
    triada_ir_signal_t small[3];
    for (size_t i = 0; i < 3; ++i) triada_ir_signal_init(&small[i]);
    CHECK_EQ_I(triada_ir_file_parse(k_sample_ir, strlen(k_sample_ir), small, 3), 3);
    for (size_t i = 0; i < 3; ++i) triada_ir_signal_free(&small[i]);

    /* CRLF line endings must parse identically */
    char crlf[4096];
    size_t j = 0;
    for (const char* p = k_sample_ir; *p && j + 2 < sizeof(crlf); ++p) {
        if (*p == '\n') {
            crlf[j++] = '\r';
        }
        crlf[j++] = *p;
    }
    crlf[j] = '\0';
    triada_ir_signal_t crlf_sig[16];
    for (size_t i = 0; i < 16; ++i) triada_ir_signal_init(&crlf_sig[i]);
    CHECK_EQ_I(triada_ir_file_parse(crlf, j, crlf_sig, 16), 7);
    for (size_t i = 0; i < 7; ++i) triada_ir_signal_free(&crlf_sig[i]);
}

static void test_parse_alloc(void) {
    size_t count = 0;
    triada_ir_signal_t* arr = triada_ir_file_parse_alloc(k_sample_ir, strlen(k_sample_ir), &count);
    CHECK(arr != NULL);
    CHECK_EQ_I(count, 7);
    if (arr) {
        CHECK(strcmp(arr[0].protocol, "NEC") == 0);
        for (size_t i = 0; i < count; ++i) triada_ir_signal_free(&arr[i]);
        free(arr);
    }
    CHECK(triada_ir_file_parse_alloc("garbage", 7, &count) == NULL);
}

/* ------------------------------------------------------------------ */
/* Serialize round-trip                                                */
/* ------------------------------------------------------------------ */

static void test_serialize_roundtrip(void) {
    static const size_t k_count = 7;
    triada_ir_signal_t in[16];
    for (size_t i = 0; i < 16; ++i) triada_ir_signal_init(&in[i]);
    CHECK_EQ_I(triada_ir_file_parse(k_sample_ir, strlen(k_sample_ir), in, 16), k_count);

    static char text[16384];
    size_t len = triada_ir_file_serialize(in, k_count, text, sizeof(text));
    CHECK(len > 0);

    /* header + Flipper-identical details */
    static const char* k_header = "Filetype: IR signals file\nVersion: 1\n";
    CHECK(strncmp(text, k_header, strlen(k_header)) == 0);
    CHECK(strstr(text, "address: 04 00 00 00") != NULL);
    CHECK(strstr(text, "command: 08 00 00 00") != NULL);
    CHECK(strstr(text, "protocol: SIRC\n") != NULL); /* Sony written canonically */
    CHECK(strstr(text, "duty_cycle: 0.330000") != NULL);
    CHECK(strstr(text, "protocol: Kaseikyo") == NULL); /* skipped */
    CHECK(strstr(text, "name: Broken") == NULL);

    triada_ir_signal_t back[16];
    for (size_t i = 0; i < 16; ++i) triada_ir_signal_init(&back[i]);
    CHECK_EQ_I(triada_ir_file_parse(text, len, back, 16), k_count);
    for (size_t i = 0; i < k_count; ++i) {
        CHECK(signal_equal(&in[i], &back[i]));
    }

    /* too-small buffer -> 0, no crash */
    char tiny[8];
    CHECK_EQ_I(triada_ir_file_serialize(in, k_count, tiny, sizeof(tiny)), 0);
    /* guard arguments */
    CHECK_EQ_I(triada_ir_file_serialize(NULL, k_count, text, sizeof(text)), 0);
    CHECK_EQ_I(triada_ir_file_serialize(in, k_count, NULL, 100), 0);
    /* empty list: header-only file, still valid */
    len = triada_ir_file_serialize(NULL, 0, text, sizeof(text));
    CHECK(len == strlen(k_header));

    for (size_t i = 0; i < k_count; ++i) {
        triada_ir_signal_free(&in[i]);
        triada_ir_signal_free(&back[i]);
    }
}

/* ------------------------------------------------------------------ */
/* NEC: exact timing vector                                            */
/* ------------------------------------------------------------------ */

static const uint16_t k_nec_expected[] = {
    /* leader */
    9000, 4500,
    /* address 0x04 (LSB first): 0,0,1,0,0,0,0,0 */
    560, 560, 560, 560, 560, 1690, 560, 560, 560, 560, 560, 560, 560, 560, 560, 560,
    /* ~address 0xFB (LSB first): 1,1,0,1,1,1,1,1 */
    560, 1690, 560, 1690, 560, 560, 560, 1690, 560, 1690, 560, 1690, 560, 1690, 560, 1690,
    /* command 0x08 (LSB first): 0,0,0,1,0,0,0,0 */
    560, 560, 560, 560, 560, 560, 560, 1690, 560, 560, 560, 560, 560, 560, 560, 560,
    /* ~command 0xF7 (LSB first): 1,1,1,0,1,1,1,1 */
    560, 1690, 560, 1690, 560, 1690, 560, 560, 560, 1690, 560, 1690, 560, 1690, 560, 1690,
    /* stop burst + gap */
    560, 40000,
};

static void test_nec_encode_exact(void) {
    triada_ir_signal_t sig;
    make_parsed(&sig, "Power", "NEC", 0x04, 0x08, false);

    uint16_t out[128];
    size_t count = 0;
    CHECK(triada_ir_encode(&sig, out, 128, &count));
    CHECK_EQ_I(count, sizeof(k_nec_expected) / sizeof(k_nec_expected[0]));
    CHECK_EQ_I(count, 68);
    for (size_t i = 0; i < count && i < sizeof(k_nec_expected) / sizeof(k_nec_expected[0]); ++i) {
        if (out[i] != k_nec_expected[i]) {
            CHECK_EQ_I(out[i], k_nec_expected[i]); /* reports the index */
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* encode -> decode round-trips                                        */
/* ------------------------------------------------------------------ */

static void test_roundtrip_one(const char* protocol, uint32_t addr, uint32_t cmd, bool ext,
                               const char* expect_protocol) {
    triada_ir_signal_t sig;
    make_parsed(&sig, "t", protocol, addr, cmd, ext);

    uint16_t out[128];
    size_t count = 0;
    CHECK(triada_ir_encode(&sig, out, 128, &count));
    CHECK(count >= 2);
    /* mark-first, strictly alternating */
    for (size_t i = 0; i < count; ++i) CHECK(out[i] > 0);

    triada_ir_signal_t dec;
    CHECK(triada_ir_decode(out, count, &dec));
    CHECK(dec.type == TRIADA_IR_TYPE_PARSED);
    CHECK(strcmp(dec.protocol, expect_protocol) == 0);
    CHECK_EQ_I(dec.address, addr);
    CHECK_EQ_I(dec.command, cmd);
    CHECK(dec.has_extended == ext);
    CHECK(dec.raw == NULL);
    triada_ir_signal_free(&dec);
}

static void test_roundtrips(void) {
    test_roundtrip_one("NEC", 0x04, 0x08, false, "NEC");
    test_roundtrip_one("NEC", 0x00, 0xFF, false, "NEC");
    test_roundtrip_one("NECext", 0x0401, 0x1208, true, "NECext");
    test_roundtrip_one("Samsung32", 0x11, 0x22, false, "Samsung32");
    test_roundtrip_one("SIRC", 0x01, 0x15, false, "SIRC");
    test_roundtrip_one("SIRC15", 0x1D, 0x2A, false, "SIRC15");
    test_roundtrip_one("SIRC20", 0x1A2B, 0x34, false, "SIRC20");
    test_roundtrip_one("RC5", 0x05, 0x0C, false, "RC5");
    test_roundtrip_one("RC5", 0x00, 0x00, false, "RC5");
    test_roundtrip_one("RC5X", 0x05, 0x15, true, "RC5X");
    test_roundtrip_one("RC6", 0x34, 0x21, false, "RC6");
    test_roundtrip_one("RC6", 0xFF, 0x00, false, "RC6");
}

/* Exact NEC vector must decode back with matching address/command. */
static void test_nec_decode_expected(void) {
    triada_ir_signal_t dec;
    CHECK(triada_ir_decode(k_nec_expected,
                           sizeof(k_nec_expected) / sizeof(k_nec_expected[0]), &dec));
    CHECK(dec.type == TRIADA_IR_TYPE_PARSED);
    CHECK(strcmp(dec.protocol, "NEC") == 0);
    CHECK_EQ_I(dec.address, 0x04);
    CHECK_EQ_I(dec.command, 0x08);
    CHECK(!dec.has_extended);
    CHECK_EQ_I(dec.frequency, 38000);
    triada_ir_signal_free(&dec);
}

/* A Flipper-style raw .ir dump of an NEC frame (built from the encoder)
 * must parse as RAW and decode back to the parsed protocol. */
static void test_decode_from_raw_text(void) {
    triada_ir_signal_t nec;
    make_parsed(&nec, "dump", "NEC", 0x04, 0x08, false);
    uint16_t out[128];
    size_t count = 0;
    CHECK(triada_ir_encode(&nec, out, 128, &count));
    triada_ir_signal_free(&nec);

    static char text[4096];
    int k = snprintf(text, sizeof(text),
                     "Filetype: IR signals file\nVersion: 1\n#\n"
                     "name: Dump\ntype: raw\nfrequency: 38000\nduty_cycle: 0.330000\ndata:");
    for (size_t i = 0; i < count && k > 0; ++i) {
        k += snprintf(text + k, sizeof(text) - (size_t)k, " %u", (unsigned)out[i]);
    }
    if (k > 0) {
        k += snprintf(text + k, sizeof(text) - (size_t)k, "\n");
    }
    CHECK(k > 0 && k < (int)sizeof(text));

    triada_ir_signal_t sig[2];
    for (size_t i = 0; i < 2; ++i) triada_ir_signal_init(&sig[i]);
    size_t skipped = 999;
    CHECK_EQ_I(triada_ir_file_parse_ex(text, (size_t)k, sig, 2, &skipped), 1);
    CHECK_EQ_I(skipped, 0);
    CHECK(sig[0].type == TRIADA_IR_TYPE_RAW);
    CHECK_EQ_I(sig[0].raw_count, count);

    uint16_t again[128];
    size_t again_count = 0;
    CHECK(triada_ir_encode(&sig[0], again, 128, &again_count));
    CHECK_EQ_I(again_count, count);

    triada_ir_signal_t dec;
    CHECK(triada_ir_decode(again, again_count, &dec));
    CHECK(dec.type == TRIADA_IR_TYPE_PARSED);
    CHECK(strcmp(dec.protocol, "NEC") == 0);
    CHECK_EQ_I(dec.address, 0x04);
    CHECK_EQ_I(dec.command, 0x08);
    triada_ir_signal_free(&dec);
    triada_ir_signal_free(&sig[0]);
}

/* +/-10% jitter on every pulse must still decode. */
static void test_decode_jitter(void) {
    triada_ir_signal_t sig;
    make_parsed(&sig, "j", "NEC", 0x04, 0x08, false);
    uint16_t out[128];
    size_t count = 0;
    CHECK(triada_ir_encode(&sig, out, 128, &count));

    uint16_t jit[128];
    for (size_t i = 0; i < count; ++i) {
        int delta = (out[i] / 10); /* 10% */
        jit[i] = (uint16_t)((i % 2 == 0) ? out[i] + delta : out[i] - delta);
        if (jit[i] == 0) jit[i] = 1;
    }
    triada_ir_signal_t dec;
    CHECK(triada_ir_decode(jit, count, &dec));
    CHECK(strcmp(dec.protocol, "NEC") == 0);
    CHECK_EQ_I(dec.address, 0x04);
    CHECK_EQ_I(dec.command, 0x08);
    triada_ir_signal_free(&dec);
    triada_ir_signal_free(&sig);
}

/* Raw dumps with the trailing stop/gap in slightly different shapes. */
static void test_decode_variants(void) {
    triada_ir_signal_t sig;
    make_parsed(&sig, "v", "NEC", 0x04, 0x08, false);
    uint16_t out[128];
    size_t count = 0;
    CHECK(triada_ir_encode(&sig, out, 128, &count));
    triada_ir_signal_free(&sig);

    /* without the final gap */
    triada_ir_signal_t dec;
    CHECK(triada_ir_decode(out, count - 1, &dec));
    CHECK(strcmp(dec.protocol, "NEC") == 0);
    triada_ir_signal_free(&dec);

    /* without the stop burst and gap */
    CHECK(triada_ir_decode(out, count - 2, &dec));
    CHECK(strcmp(dec.protocol, "NEC") == 0);
    CHECK_EQ_I(dec.command, 0x08);
    triada_ir_signal_free(&dec);
}

/* ------------------------------------------------------------------ */
/* RAW fallback                                                        */
/* ------------------------------------------------------------------ */

static void test_raw_fallback(void) {
    static const uint16_t noise[] = {440, 440, 440, 1320, 2600, 440, 3000, 800};
    triada_ir_signal_t dec;
    CHECK(triada_ir_decode(noise, sizeof(noise) / sizeof(noise[0]), &dec));
    CHECK(dec.type == TRIADA_IR_TYPE_RAW);
    CHECK(strcmp(dec.protocol, "RAW") == 0);
    CHECK_EQ_I(dec.raw_count, sizeof(noise) / sizeof(noise[0]));
    CHECK(memcmp(dec.raw, noise, sizeof(noise)) == 0);
    CHECK_EQ_I(dec.frequency, 38000);
    CHECK(duty_near(dec.duty_cycle, 0.33f));
    /* RAW signals re-encode to themselves */
    uint16_t out[32];
    size_t count = 0;
    CHECK(triada_ir_encode(&dec, out, 32, &count));
    CHECK_EQ_I(count, dec.raw_count);
    CHECK(memcmp(out, noise, sizeof(noise)) == 0);
    triada_ir_signal_free(&dec);
    CHECK(dec.raw == NULL && dec.raw_count == 0);
}

/* ------------------------------------------------------------------ */
/* Invalid input handling                                              */
/* ------------------------------------------------------------------ */

static void test_invalid(void) {
    triada_ir_signal_t sig;

    /* decode guards */
    CHECK(!triada_ir_decode(NULL, 10, &sig));
    CHECK(!triada_ir_decode(k_nec_expected, 0, &sig));
    CHECK(!triada_ir_decode(k_nec_expected, 10, NULL));
    /* tiny list -> RAW, not a crash */
    static const uint16_t tiny[] = {9000};
    CHECK(triada_ir_decode(tiny, 1, &sig));
    CHECK(sig.type == TRIADA_IR_TYPE_RAW);
    triada_ir_signal_free(&sig);

    /* out-of-range address/command per protocol */
    make_parsed(&sig, "x", "NEC", 0x1234, 0x08, false);
    uint16_t out[128];
    size_t count = 0;
    CHECK(!triada_ir_encode(&sig, out, 128, &count));
    make_parsed(&sig, "x", "RC5", 0x3F, 0x0C, false); /* addr needs 5 bits */
    CHECK(!triada_ir_encode(&sig, out, 128, &count));
    make_parsed(&sig, "x", "SIRC", 0xFF, 0x15, false); /* addr needs 5 bits */
    CHECK(!triada_ir_encode(&sig, out, 128, &count));

    /* unknown protocol */
    make_parsed(&sig, "x", "Kaseikyo", 0x01, 0x02, false);
    CHECK(!triada_ir_encode(&sig, out, 128, &count));
    make_parsed(&sig, "x", "RAW", 0x01, 0x02, false);
    CHECK(!triada_ir_encode(&sig, out, 128, &count));
    make_parsed(&sig, "x", "", 0x01, 0x02, false);
    CHECK(!triada_ir_encode(&sig, out, 128, &count));

    /* capacity: NEC needs 68 entries */
    make_parsed(&sig, "x", "NEC", 0x04, 0x08, false);
    CHECK(!triada_ir_encode(&sig, out, 10, &count));
    CHECK_EQ_I(count, 0);

    /* parse guards */
    CHECK_EQ_I(triada_ir_file_parse(NULL, 10, out ? (triada_ir_signal_t*)0 : NULL, 0), 0);
    CHECK_EQ_I(triada_ir_file_parse("name: X\n", 8, NULL, 4), 0);
    /* missing header -> refused */
    static const char* no_header = "name: Power\ntype: parsed\nprotocol: NEC\n"
                                   "address: 04 00 00 00\ncommand: 08 00 00 00\n";
    triada_ir_signal_t tmp[2];
    for (size_t i = 0; i < 2; ++i) triada_ir_signal_init(&tmp[i]);
    CHECK_EQ_I(triada_ir_file_parse(no_header, strlen(no_header), tmp, 2), 0);
    /* wrong filetype / version */
    static const char* bad_type = "Filetype: JSON\nVersion: 1\nname: A\ntype: parsed\n"
                                  "protocol: NEC\naddress: 04 00 00 00\ncommand: 08 00 00 00\n";
    CHECK_EQ_I(triada_ir_file_parse(bad_type, strlen(bad_type), tmp, 2), 0);
    static const char* bad_ver = "Filetype: IR signals file\nVersion: 2\nname: A\ntype: parsed\n"
                                 "protocol: NEC\naddress: 04 00 00 00\ncommand: 08 00 00 00\n";
    CHECK_EQ_I(triada_ir_file_parse(bad_ver, strlen(bad_ver), tmp, 2), 0);
    /* broken data line -> raw entry skipped */
    static const char* bad_data = "Filetype: IR signals file\nVersion: 1\n#\nname: R\n"
                                  "type: raw\nfrequency: 38000\nduty_cycle: 0.330000\n"
                                  "data: 9000 abc 560\n";
    CHECK_EQ_I(triada_ir_file_parse(bad_data, strlen(bad_data), tmp, 2), 0);
    for (size_t i = 0; i < 2; ++i) triada_ir_signal_free(&tmp[i]);

    /* NEC42-style longer frame must NOT decode as NEC/NECext */
    uint16_t nec42[128];
    size_t n42 = 0;
    nec42[n42++] = 9000;
    nec42[n42++] = 4500;
    for (int i = 0; i < 42; ++i) {
        nec42[n42++] = 560;
        nec42[n42++] = (i % 3 == 0) ? 1690 : 560;
    }
    CHECK(triada_ir_decode(nec42, n42, &sig));
    CHECK(sig.type == TRIADA_IR_TYPE_RAW); /* fell through, no false NEC */
    triada_ir_signal_free(&sig);
}

/* ------------------------------------------------------------------ */
/* Protocol metadata helpers                                           */
/* ------------------------------------------------------------------ */

static void test_protocol_meta(void) {
    CHECK(strcmp(triada_ir_protocol_name(TRIADA_IR_PROTOCOL_SIRC12), "SIRC") == 0);
    CHECK(strcmp(triada_ir_protocol_name(TRIADA_IR_PROTOCOL_RAW), "RAW") == 0);
    CHECK(strcmp(triada_ir_protocol_name((triada_ir_protocol_t)-5), "") == 0);

    CHECK(triada_ir_protocol_by_name("Samsung32") == TRIADA_IR_PROTOCOL_SAMSUNG32);
    CHECK(triada_ir_protocol_by_name("sirc15") == TRIADA_IR_PROTOCOL_SIRC15);
    CHECK(triada_ir_protocol_by_name("Sony") == TRIADA_IR_PROTOCOL_SIRC12);
    CHECK(triada_ir_protocol_by_name("RC5X") == TRIADA_IR_PROTOCOL_RC5X);
    CHECK(triada_ir_protocol_by_name("nope") == TRIADA_IR_PROTOCOL_UNKNOWN);
    CHECK(triada_ir_protocol_by_name(NULL) == TRIADA_IR_PROTOCOL_UNKNOWN);

    CHECK_EQ_I(triada_ir_protocol_frequency_hz(TRIADA_IR_PROTOCOL_RC5), 36000);
    CHECK_EQ_I(triada_ir_protocol_frequency_hz(TRIADA_IR_PROTOCOL_SIRC20), 40000);
    CHECK_EQ_I(triada_ir_protocol_frequency_hz(TRIADA_IR_PROTOCOL_NEC), 38000);
    CHECK_EQ_I(triada_ir_protocol_repeat_min(TRIADA_IR_PROTOCOL_SIRC15), 3);
    CHECK_EQ_I(triada_ir_protocol_repeat_min(TRIADA_IR_PROTOCOL_RC6), 1);
    CHECK(duty_near(triada_ir_protocol_duty_cycle(TRIADA_IR_PROTOCOL_NEC), 0.33f));
}

/* ------------------------------------------------------------------ */
/* Signal helpers                                                      */
/* ------------------------------------------------------------------ */

static void test_signal_helpers(void) {
    triada_ir_signal_t sig;
    triada_ir_signal_init(&sig);
    CHECK_EQ_I(sig.frequency, 38000);
    CHECK(duty_near(sig.duty_cycle, 0.33f));
    CHECK(sig.raw == NULL);

    static const uint16_t t[] = {100, 200, 300};
    CHECK(triada_ir_signal_set_raw(&sig, t, 3, 40000, 0.5f));
    CHECK(sig.type == TRIADA_IR_TYPE_RAW);
    CHECK_EQ_I(sig.frequency, 40000);
    CHECK(duty_near(sig.duty_cycle, 0.5f));
    triada_ir_signal_free(&sig);
    CHECK(sig.raw == NULL && sig.raw_count == 0);

    /* double free must be safe */
    triada_ir_signal_free(&sig);

    /* invalid set_raw */
    CHECK(!triada_ir_signal_set_raw(&sig, NULL, 3, 38000, 0.33f));
    CHECK(!triada_ir_signal_set_raw(&sig, t, 0, 38000, 0.33f));

    triada_ir_signal_init(&sig);
    CHECK(!triada_ir_encode(NULL, NULL, 0, NULL));
    uint16_t out[8];
    size_t count = 7;
    CHECK(!triada_ir_encode(&sig, out, 8, &count));
    CHECK_EQ_I(count, 0);
}

/* ------------------------------------------------------------------ */
/* IR libraries (universal remotes)                                    */
/* ------------------------------------------------------------------ */

static char* read_file_all(const char* path, size_t* out_len) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char* buf = (char*)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

static void test_library_parse(void) {
    static const char* lib =
        "Filetype: IR library file\nVersion: 1\n#\n"
        "name: Power\ntype: parsed\nprotocol: NEC\naddress: 04 00 00 00\ncommand: 08 00 00 00\n#\n"
        "name: Mute\ntype: parsed\nprotocol: RC6\naddress: 01 00 00 00\ncommand: 0A 00 00 00\n#\n"
        "name: Power\ntype: parsed\nprotocol: NECext\naddress: 04 00 00 00\ncommand: 0B 00 00 00\n";
    size_t len = strlen(lib);

    /* Library header is accepted by the regular .ir parser too. */
    triada_ir_signal_t sigs[4];
    for (int i = 0; i < 4; ++i) triada_ir_signal_init(&sigs[i]);
    size_t skipped = 0;
    CHECK_EQ_I(triada_ir_file_parse_ex(lib, len, sigs, 4, &skipped), 3);
    CHECK_EQ_I(skipped, 0);
    CHECK(strcmp(sigs[0].name, "Power") == 0 && sigs[0].command == 0x08);
    CHECK(strcmp(sigs[1].name, "Mute") == 0 && sigs[1].command == 0x0A);
    CHECK(strcmp(sigs[2].protocol, "NECext") == 0 && sigs[2].command == 0x0B);
    for (size_t i = 0; i < 3; ++i) triada_ir_signal_free(&sigs[i]);

    size_t offs[4] = {0};
    CHECK_EQ_I(triada_ir_lib_find(lib, len, "Power", offs, 4), 2);
    CHECK_EQ_I(triada_ir_lib_find(lib, len, "Power", offs, 1), 2);
    CHECK_EQ_I(triada_ir_lib_find(lib, len, "Mute", NULL, 0), 1);
    CHECK_EQ_I(triada_ir_lib_find(lib, len, "Nope", offs, 4), 0);
    CHECK_EQ_I(triada_ir_lib_find(lib, len, "power", offs, 4), 0); /* exact match */
    CHECK_EQ_I(triada_ir_lib_find(NULL, len, "Power", offs, 4), 0);
    CHECK_EQ_I(triada_ir_lib_find(lib, len, NULL, offs, 4), 0);
    static const char* no_hdr =
        "name: Power\ntype: parsed\nprotocol: NEC\naddress: 04 00 00 00\ncommand: 08 00 00 00\n";
    CHECK_EQ_I(triada_ir_lib_find(no_hdr, strlen(no_hdr), "Power", offs, 4), 0);

    CHECK_EQ_I(triada_ir_lib_find(lib, len, "Power", offs, 4), 2);
    triada_ir_signal_t s;
    triada_ir_signal_init(&s);
    CHECK(triada_ir_lib_read(lib, len, offs[0], &s));
    CHECK(strcmp(s.name, "Power") == 0 && s.type == TRIADA_IR_TYPE_PARSED);
    CHECK(strcmp(s.protocol, "NEC") == 0 && s.address == 0x04 && s.command == 0x08);
    triada_ir_signal_free(&s);
    CHECK(triada_ir_lib_read(lib, len, offs[1], &s));
    CHECK(strcmp(s.protocol, "NECext") == 0 && s.command == 0x0B && s.has_extended);
    triada_ir_signal_free(&s);
    CHECK(!triada_ir_lib_read(lib, len, len, &s));
    CHECK(!triada_ir_lib_read(NULL, len, 0, &s));
    CHECK(!triada_ir_lib_read(lib, len, 0, NULL));

    /* RAW entry above the old 512 limit must parse (1024 parity). */
    static const char* lib_raw =
        "Filetype: IR library file\nVersion: 1\n#\nname: Big\n"
        "type: raw\nfrequency: 38000\nduty_cycle: 0.33\ndata:";
    size_t rl = strlen(lib_raw);
    char rawbuf[8192];
    memcpy(rawbuf, lib_raw, rl);
    for (int i = 0; i < 600; ++i) {
        int k = snprintf(rawbuf + rl, sizeof(rawbuf) - rl, "%s", i ? " 560" : " 9000");
        if (k <= 0 || (size_t)k >= sizeof(rawbuf) - rl) break;
        rl += (size_t)k;
    }
    rawbuf[rl++] = '\n';
    rawbuf[rl] = '\0';
    size_t roff[2] = {0};
    CHECK_EQ_I(triada_ir_lib_find(rawbuf, rl, "Big", roff, 2), 1);
    CHECK(triada_ir_lib_read(rawbuf, rl, roff[0], &s));
    CHECK(s.type == TRIADA_IR_TYPE_RAW && s.raw_count == 600);
    CHECK(s.raw != NULL && s.raw[0] == 9000 && s.raw[1] == 560);
    triada_ir_signal_free(&s);
}

static void test_universal_catalogue(void) {
    CHECK_EQ_I(triada_ir_universal_count(), 9);
    CHECK(triada_ir_universal_get(9) == NULL);
    CHECK(triada_ir_universal_get((size_t)-1) == NULL);
    static const char* const titles[9] = {
        "TVs", "Audio", "Projectors", "LEDs", "Fans",
        "ACs", "Blu-ray/DVD", "Monitors", "Digital Signs"};
    size_t total_entries = 0;
    for (size_t c = 0; c < triada_ir_universal_count(); ++c) {
        const triada_ir_universal_category_t* cat = triada_ir_universal_get(c);
        CHECK(cat != NULL);
        if (!cat) continue;
        CHECK(strcmp(cat->title, titles[c]) == 0);
        CHECK(cat->file != NULL && strstr(cat->file, ".ir") != NULL);
        CHECK(cat->button_count > 0 && cat->buttons != NULL);
        char path[256];
        snprintf(path, sizeof(path), "../../components/triada_ir/assets/%s", cat->file);
        size_t flen = 0;
        char* text = read_file_all(path, &flen);
        CHECK(text != NULL);
        if (!text) continue;
        for (size_t b = 0; b < cat->button_count; ++b) {
            size_t offs[600];
            size_t got = triada_ir_lib_find(text, flen, cat->buttons[b], offs, 600);
            CHECK(got > 0);
            size_t ok = 0;
            for (size_t i = 0; i < got; ++i) {
                triada_ir_signal_t sig;
                if (triada_ir_lib_read(text, flen, offs[i], &sig)) {
                    ok++;
                    triada_ir_signal_free(&sig);
                }
            }
            CHECK(ok > 0);
            total_entries += ok;
        }
        free(text);
    }
    /* Every universal button of every Momentum library is usable. */
    CHECK_EQ_I(total_entries, 3147);
}

/* ------------------------------------------------------------------ */

int main(void) {
    test_parse_sample();
    test_parse_alloc();
    test_serialize_roundtrip();
    test_nec_encode_exact();
    test_roundtrips();
    test_nec_decode_expected();
    test_decode_from_raw_text();
    test_decode_jitter();
    test_decode_variants();
    test_raw_fallback();
    test_invalid();
    test_protocol_meta();
    test_signal_helpers();
    test_library_parse();
    test_universal_catalogue();

    if (g_fail == 0) {
        printf("ALL IR CORE TESTS PASSED\n");
        return 0;
    }
    printf("IR CORE TESTS FAILED: %d check(s)\n", g_fail);
    return 1;
}
