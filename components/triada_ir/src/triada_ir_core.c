/*
 * triada_ir_core.c - pure, host-portable IR logic for TriadaOS.
 *
 * Contains no ESP-IDF code (compiles on PC with MSVC/clang for host tests):
 *   - Flipper ".ir" file parsing / serialization
 *   - protocol encoders  (signal  -> mark/space timings, us, mark first)
 *   - protocol decoders  (timings -> signal, +/-25% pulse tolerance, else RAW)
 *
 * All timing constants follow Flipper's lib/infrared so that .ir files and
 * on-air waveforms stay compatible with Flipper/Momentum devices.
 */

#include "triada_ir.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Limits                                                              */
/* ------------------------------------------------------------------ */

#define IR_NAME_CAP 32u
#define IR_PROTO_CAP 16u

/* Manchester half-bit periods in us (Flipper values). */
#define IR_RC5_T 888u  /* RC5/RC5X half-quant */
#define IR_RC6_T 444u  /* RC6 half-quant      */
#define IR_RC6_PRE_MARK 2666u  /* 6T leader mark  */
#define IR_RC6_PRE_SPACE 889u  /* 2T leader space */

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

/* Pulse tolerance: +/-25% of the target duration (task convention). */
static bool ir_near(uint32_t value, uint32_t target) {
    uint32_t tol = target / 4u + 1u;
    return (value + tol >= target) && (value <= target + tol);
}

static bool ir_is_sep(char c) {
    return c == ' ' || c == '\t';
}

/* Case-insensitive string equality (ASCII), NUL-terminated arguments. */
static bool ir_ieq(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

/* Case-insensitive equality against a bounded (not NUL-terminated) token. */
static bool ir_ieq_n(const char* a, size_t len, const char* b) {
    size_t blen = strlen(b);
    if (len != blen) return false;
    for (size_t i = 0; i < len; ++i) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    }
    return true;
}

static void ir_trim(const char** s, size_t* len) {
    while (*len > 0 && ir_is_sep((*s)[0])) {
        ++(*s);
        --(*len);
    }
    while (*len > 0 && ir_is_sep((*s)[*len - 1])) {
        --(*len);
    }
}

/* Copy at most cap-1 characters, always NUL-terminating. */
static void ir_strncpy(char* dst, size_t cap, const char* src, size_t len) {
    if (cap == 0) return;
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

/* Parse a bounded decimal token (digits only). Returns false on garbage or
 * values above 0xFFFFFFFF. */
static bool ir_parse_u32(const char* s, size_t len, uint32_t* out) {
    if (len == 0 || len > 10) return false;
    unsigned long long v = 0;
    for (size_t i = 0; i < len; ++i) {
        if (!isdigit((unsigned char)s[i])) return false;
        v = v * 10u + (unsigned long long)(s[i] - '0');
        if (v > 0xFFFFFFFFull) return false;
    }
    *out = (uint32_t)v;
    return true;
}

static int ir_hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Token iterator over a bounded region (whitespace-separated). */
typedef struct {
    const char* s;
    size_t len;
    size_t pos;
} ir_tok_t;

static bool ir_tok_next(ir_tok_t* tk, const char** out, size_t* out_len) {
    while (tk->pos < tk->len && ir_is_sep(tk->s[tk->pos])) ++tk->pos;
    if (tk->pos >= tk->len) return false;
    const char* start = tk->s + tk->pos;
    size_t begin = tk->pos;
    while (tk->pos < tk->len && !ir_is_sep(tk->s[tk->pos])) ++tk->pos;
    *out = start;
    *out_len = tk->pos - begin;
    return true;
}

/* ------------------------------------------------------------------ */
/* Signal lifecycle                                                    */
/* ------------------------------------------------------------------ */

void triada_ir_signal_init(triada_ir_signal_t* sig) {
    if (!sig) return;
    memset(sig, 0, sizeof(*sig));
    sig->frequency = 38000;
    sig->duty_cycle = 0.33f;
}

void triada_ir_signal_free(triada_ir_signal_t* sig) {
    if (!sig) return;
    free(sig->raw);
    sig->raw = NULL;
    sig->raw_count = 0;
}

bool triada_ir_signal_set_raw(triada_ir_signal_t* sig, const uint16_t* timings, size_t count,
                              uint16_t frequency_hz, float duty_cycle) {
    if (!sig || !timings || count == 0 || count > TRIADA_IR_MAX_RAW_TIMINGS) return false;
    uint16_t* buf = malloc(count * sizeof(uint16_t));
    if (!buf) return false;
    memcpy(buf, timings, count * sizeof(uint16_t));
    free(sig->raw);
    sig->raw = buf;
    sig->raw_count = count;
    sig->type = TRIADA_IR_TYPE_RAW;
    ir_strncpy(sig->protocol, IR_PROTO_CAP, "RAW", 3);
    sig->frequency = frequency_hz;
    sig->duty_cycle = (duty_cycle > 0.0f && duty_cycle <= 1.0f) ? duty_cycle : 0.33f;
    return true;
}

/* ------------------------------------------------------------------ */
/* Protocol metadata                                                   */
/* ------------------------------------------------------------------ */

static const char* const k_proto_names[] = {
    "NEC",                                          /* TRIADA_IR_PROTOCOL_NEC      */
    "NECext",                                       /* TRIADA_IR_PROTOCOL_NEC_EXT  */
    "Samsung32",                                    /* TRIADA_IR_PROTOCOL_SAMSUNG32*/
    "SIRC",                                         /* TRIADA_IR_PROTOCOL_SIRC12   */
    "SIRC15",                                       /* TRIADA_IR_PROTOCOL_SIRC15   */
    "SIRC20",                                       /* TRIADA_IR_PROTOCOL_SIRC20   */
    "RC5",                                          /* TRIADA_IR_PROTOCOL_RC5      */
    "RC5X",                                         /* TRIADA_IR_PROTOCOL_RC5X     */
    "RC6",                                          /* TRIADA_IR_PROTOCOL_RC6      */
    "RAW",                                          /* TRIADA_IR_PROTOCOL_RAW      */
};

const char* triada_ir_protocol_name(triada_ir_protocol_t p) {
    if (p < TRIADA_IR_PROTOCOL_NEC || p > TRIADA_IR_PROTOCOL_RAW) return "";
    return k_proto_names[p];
}

triada_ir_protocol_t triada_ir_protocol_by_name(const char* name) {
    if (!name) return TRIADA_IR_PROTOCOL_UNKNOWN;
    /* Common alias: some tools write "Sony" for 12-bit SIRC. */
    if (ir_ieq(name, "Sony")) return TRIADA_IR_PROTOCOL_SIRC12;
    for (int p = TRIADA_IR_PROTOCOL_NEC; p <= TRIADA_IR_PROTOCOL_RAW; ++p) {
        if (ir_ieq(name, k_proto_names[p])) return (triada_ir_protocol_t)p;
    }
    return TRIADA_IR_PROTOCOL_UNKNOWN;
}

uint32_t triada_ir_protocol_frequency_hz(triada_ir_protocol_t p) {
    switch (p) {
    case TRIADA_IR_PROTOCOL_SIRC12:
    case TRIADA_IR_PROTOCOL_SIRC15:
    case TRIADA_IR_PROTOCOL_SIRC20:
        return 40000;
    case TRIADA_IR_PROTOCOL_RC5:
    case TRIADA_IR_PROTOCOL_RC5X:
    case TRIADA_IR_PROTOCOL_RC6:
        return 36000;
    case TRIADA_IR_PROTOCOL_NEC:
    case TRIADA_IR_PROTOCOL_NEC_EXT:
    case TRIADA_IR_PROTOCOL_SAMSUNG32:
    case TRIADA_IR_PROTOCOL_RAW:
    default:
        return 38000;
    }
}

float triada_ir_protocol_duty_cycle(triada_ir_protocol_t p) {
    (void)p;
    return 0.33f;
}

uint8_t triada_ir_protocol_repeat_min(triada_ir_protocol_t p) {
    switch (p) {
    case TRIADA_IR_PROTOCOL_SIRC12:
    case TRIADA_IR_PROTOCOL_SIRC15:
    case TRIADA_IR_PROTOCOL_SIRC20:
        return 3;
    default:
        return 1;
    }
}

/* ------------------------------------------------------------------ */
/* PWM (pulse distance/width) protocol specs                           */
/* ------------------------------------------------------------------ */

typedef struct {
    const char* name;
    uint16_t pre_mark;
    uint16_t pre_space;
    uint16_t bit1_mark;
    uint16_t bit1_space;
    uint16_t bit0_mark;
    uint16_t bit0_space;
    uint16_t stop_mark;    /* 0 = no stop burst (SIRC) */
    uint16_t gap;          /* trailing gap, or frame period when gap_is_period */
    bool gap_is_period;
    uint8_t bits;          /* payload bit count   */
    uint8_t addr_bits;
    uint8_t cmd_bits;
    uint16_t carrier_hz;
    uint8_t repeats;
} ir_pwm_spec_t;

static const ir_pwm_spec_t k_nec_spec = {
    "NEC", 9000, 4500, 560, 1690, 560, 560, 560, 40000, false, 32, 8, 8, 38000, 1
};
static const ir_pwm_spec_t k_necext_spec = {
    "NECext", 9000, 4500, 560, 1690, 560, 560, 560, 40000, false, 32, 16, 16, 38000, 1
};
static const ir_pwm_spec_t k_samsung_spec = {
    "Samsung32", 4500, 4500, 550, 1650, 550, 550, 550, 46000, false, 32, 8, 8, 38000, 1
};
static const ir_pwm_spec_t k_sirc_spec = {
    "SIRC", 2400, 600, 600, 1200, 600, 600, 0, 45000, true, 12, 5, 7, 40000, 3
};
static const ir_pwm_spec_t k_sirc15_spec = {
    "SIRC15", 2400, 600, 600, 1200, 600, 600, 0, 45000, true, 15, 8, 7, 40000, 3
};
static const ir_pwm_spec_t k_sirc20_spec = {
    "SIRC20", 2400, 600, 600, 1200, 600, 600, 0, 45000, true, 20, 13, 7, 40000, 3
};

/* ------------------------------------------------------------------ */
/* Encoding                                                            */
/* ------------------------------------------------------------------ */

static bool ir_put(uint16_t* out, size_t max, size_t* n, uint32_t v) {
    if (*n >= max) return false;
    out[(*n)++] = (v > 65535u) ? 65535u : (uint16_t)v;
    return true;
}

/* 32-bit payload words, LSB transmitted first (Flipper layout). */
static uint32_t ir_nec_word(uint32_t addr, uint32_t cmd, bool extended) {
    if (extended) {
        return (addr & 0xFFFFu) | ((cmd & 0xFFFFu) << 16);
    }
    uint32_t a = addr & 0xFFu;
    uint32_t c = cmd & 0xFFu;
    return a | ((~a & 0xFFu) << 8) | (c << 16) | ((~c & 0xFFu) << 24);
}

static uint32_t ir_samsung_word(uint32_t addr, uint32_t cmd) {
    uint32_t a = addr & 0xFFu;
    uint32_t c = cmd & 0xFFu;
    return a | (a << 8) | (c << 16) | ((~c & 0xFFu) << 24);
}

static uint32_t ir_sirc_word(uint32_t addr, uint32_t cmd, uint8_t bits) {
    uint32_t a = (bits == 12) ? (addr & 0x1Fu) : (bits == 15) ? (addr & 0xFFu) : (addr & 0x1FFFu);
    return (cmd & 0x7Fu) | (a << 7);
}

static bool ir_encode_pwm(const ir_pwm_spec_t* sp, uint32_t word, uint16_t* out, size_t max,
                          size_t* count) {
    size_t n = 0;
    uint32_t sum = 0;
    if (!ir_put(out, max, &n, sp->pre_mark)) return false;
    if (!ir_put(out, max, &n, sp->pre_space)) return false;
    sum = (uint32_t)sp->pre_mark + sp->pre_space;
    for (uint32_t i = 0; i < sp->bits; ++i) {
        uint32_t space = ((word >> i) & 1u) ? sp->bit1_space : sp->bit0_space;
        if (!ir_put(out, max, &n, sp->bit1_mark)) return false;
        if (!ir_put(out, max, &n, space)) return false;
        sum += (uint32_t)sp->bit1_mark + space;
    }
    if (sp->stop_mark) {
        if (!ir_put(out, max, &n, sp->stop_mark)) return false;
        sum += sp->stop_mark;
    }
    /* NEC/Samsung: fixed gap after the stop burst; SIRC: pad to the frame
     * period so back-to-back repeats keep the protocol timing. */
    uint32_t gap = sp->gap_is_period ? (sp->gap - sum) : sp->gap;
    if (!ir_put(out, max, &n, gap)) return false;
    *count = n;
    return true;
}

/* Run-length helper for Manchester encoders: accumulates half-bit levels,
 * merges equal neighbours into single durations and drops the trailing space
 * run (the inter-frame gap provides it; this mirrors Flipper's "don't encode
 * last space" behaviour and is what decoders expect). */
typedef struct {
    uint16_t* out;
    size_t max;
    size_t n;
    int prev_level;  /* -1 = empty */
    uint32_t run;
    bool first;      /* no run emitted yet */
    bool ov;
} ir_runmer_t;

static void ir_rm_push(ir_runmer_t* r, int level, uint32_t dur) {
    if (r->prev_level < 0) {
        r->prev_level = level;
        r->run = dur;
        return;
    }
    if (level == r->prev_level) {
        r->run += dur;
        return;
    }
    /* The list must start with a mark: the leading space run of RC5 frames
     * (which merge into the inter-frame gap) is stripped here. */
    if (!(r->first && r->prev_level == 0)) {
        if (!ir_put(r->out, r->max, &r->n, r->run)) r->ov = true;
        r->first = false;
    }
    r->prev_level = level;
    r->run = dur;
}

static bool ir_rm_finish(ir_runmer_t* r, size_t* count) {
    if (r->prev_level >= 0 && r->prev_level == 1) {
        /* keep a trailing mark, drop a trailing space */
        if (!ir_put(r->out, r->max, &r->n, r->run)) r->ov = true;
    }
    *count = r->n;
    return !r->ov;
}

/* RC5/RC5X frame: S1(1) S2(1|0) T A4..A0 C5..C0, stored LSB-first, each bit
 * sent as two half-quants of T us. Flipper convention: stored bit b is sent
 * inverted, so wire halves are (e, ~e) with e = ~b, i.e. on the wire
 * b=0 -> mark,space and b=1 -> space,mark. The leading space of the first
 * bit merges with the inter-frame gap and is stripped (mark-first list). */
static bool ir_encode_rc5(uint32_t addr, uint32_t cmd, bool extended, uint16_t* out, size_t max,
                          size_t* count) {
    uint16_t stored = 0x0001; /* start bit S1 */
    if (!extended) stored |= 0x0002; /* S2: 1 for RC5, 0 for RC5X */
    for (int i = 0; i < 5; ++i) {
        if (addr & (0x10u >> i)) stored |= (uint16_t)(1u << (3 + i));
    }
    for (int i = 0; i < 6; ++i) {
        if (cmd & (0x20u >> i)) stored |= (uint16_t)(1u << (8 + i));
    }
    uint16_t e = (uint16_t)(~stored) & 0x3FFFu;

    ir_runmer_t rm = {out, max, 0, -1, 0, true, false};
    for (int k = 0; k < 14; ++k) {
        int level = (int)((e >> k) & 1u);
        ir_rm_push(&rm, level, IR_RC5_T);
        ir_rm_push(&rm, !level, IR_RC5_T);
    }
    return ir_rm_finish(&rm, count);
}

/* RC6 mode 0 frame: leader 6T/2T, then 21 bits LSB-first: start(1), mode(000),
 * toggle (double-length quants), addr8 MSB-first, cmd8 MSB-first. No data
 * inversion, so wire halves are (b, ~b): b=0 -> space,mark, b=1 -> mark,space. */
static bool ir_encode_rc6(uint32_t addr, uint32_t cmd, bool toggle, uint16_t* out, size_t max,
                          size_t* count) {
    uint32_t stored = 1u | (toggle ? (1u << 4) : 0u);
    for (int i = 0; i < 8; ++i) {
        if (addr & (0x80u >> i)) stored |= 1u << (5 + i);
    }
    for (int i = 0; i < 8; ++i) {
        if (cmd & (0x80u >> i)) stored |= 1u << (13 + i);
    }

    ir_runmer_t rm = {out, max, 0, -1, 0, true, false};
    ir_rm_push(&rm, 1, IR_RC6_PRE_MARK);
    ir_rm_push(&rm, 0, IR_RC6_PRE_SPACE);
    for (int k = 0; k < 21; ++k) {
        int level = (int)((stored >> k) & 1u);
        uint32_t half = (k == 4) ? (2u * IR_RC6_T) : IR_RC6_T;
        ir_rm_push(&rm, level, half);
        ir_rm_push(&rm, !level, half);
    }
    return ir_rm_finish(&rm, count);
}

bool triada_ir_encode(const triada_ir_signal_t* sig, uint16_t* out_us, size_t max, size_t* count) {
    if (count) *count = 0;
    if (!sig || !out_us || max == 0 || !count) return false;

    if (sig->type == TRIADA_IR_TYPE_RAW) {
        if (!sig->raw || sig->raw_count == 0 || sig->raw_count > max) return false;
        memcpy(out_us, sig->raw, sig->raw_count * sizeof(uint16_t));
        *count = sig->raw_count;
        return true;
    }

    triada_ir_protocol_t p = triada_ir_protocol_by_name(sig->protocol);
    if (p == TRIADA_IR_PROTOCOL_UNKNOWN || p == TRIADA_IR_PROTOCOL_RAW) return false;

    switch (p) {
    case TRIADA_IR_PROTOCOL_NEC:
        if (sig->address > 0xFFu || sig->command > 0xFFu) return false;
        return ir_encode_pwm(&k_nec_spec, ir_nec_word(sig->address, sig->command, false), out_us,
                             max, count);
    case TRIADA_IR_PROTOCOL_NEC_EXT:
        if (sig->address > 0xFFFFu || sig->command > 0xFFFFu) return false;
        return ir_encode_pwm(&k_necext_spec, ir_nec_word(sig->address, sig->command, true), out_us,
                             max, count);
    case TRIADA_IR_PROTOCOL_SAMSUNG32:
        if (sig->address > 0xFFu || sig->command > 0xFFu) return false;
        return ir_encode_pwm(&k_samsung_spec, ir_samsung_word(sig->address, sig->command), out_us,
                             max, count);
    case TRIADA_IR_PROTOCOL_SIRC12:
        if (sig->address > 0x1Fu || sig->command > 0x7Fu) return false;
        return ir_encode_pwm(&k_sirc_spec, ir_sirc_word(sig->address, sig->command, 12), out_us,
                             max, count);
    case TRIADA_IR_PROTOCOL_SIRC15:
        if (sig->address > 0xFFu || sig->command > 0x7Fu) return false;
        return ir_encode_pwm(&k_sirc15_spec, ir_sirc_word(sig->address, sig->command, 15), out_us,
                             max, count);
    case TRIADA_IR_PROTOCOL_SIRC20:
        if (sig->address > 0x1FFFu || sig->command > 0x7Fu) return false;
        return ir_encode_pwm(&k_sirc20_spec, ir_sirc_word(sig->address, sig->command, 20), out_us,
                             max, count);
    case TRIADA_IR_PROTOCOL_RC5:
    case TRIADA_IR_PROTOCOL_RC5X:
        if (sig->address > 0x1Fu || sig->command > 0x3Fu) return false;
        return ir_encode_rc5(sig->address, sig->command, p == TRIADA_IR_PROTOCOL_RC5X, out_us, max,
                             count);
    case TRIADA_IR_PROTOCOL_RC6:
        if (sig->address > 0xFFu || sig->command > 0xFFu) return false;
        return ir_encode_rc6(sig->address, sig->command, false /* toggle */, out_us, max, count);
    default:
        return false;
    }
}

/* ------------------------------------------------------------------ */
/* Decoding                                                            */
/* ------------------------------------------------------------------ */

/* Generic PWM frame decode (NEC family / Samsung32 / SIRC). Collects
 * bit pairs until the list ends or a non-bit duration terminates the frame.
 * `lens` lists the acceptable payload lengths (NEC42-style longer frames are
 * rejected so they fall through to RAW instead of decoding as NEC). */
static bool ir_decode_pwm(const uint16_t* t, size_t count, const ir_pwm_spec_t* sp,
                          const uint8_t* lens, size_t lens_count, uint32_t* word_out,
                          uint8_t* bits_out) {
    uint8_t max_len = 0;
    for (size_t i = 0; i < lens_count; ++i) {
        if (lens[i] > max_len) max_len = lens[i];
    }
    if (count < 2u + 2u) return false;
    if (!ir_near(t[0], sp->pre_mark) || !ir_near(t[1], sp->pre_space)) return false;

    uint32_t word = 0;
    uint8_t bits = 0;
    size_t i = 2;
    while (i + 1 < count) {
        if (!ir_near(t[i], sp->bit1_mark)) break; /* stop burst / gap / junk */
        bool one;
        if (ir_near(t[i + 1], sp->bit1_space)) {
            one = true;
        } else if (ir_near(t[i + 1], sp->bit0_space)) {
            one = false;
        } else {
            break; /* inter-frame gap -> frame complete */
        }
        if (bits >= max_len) return false; /* longer than any supported variant */
        word |= (uint32_t)one << bits;
        ++bits;
        i += 2;
    }

    bool len_ok = false;
    for (size_t k = 0; k < lens_count; ++k) {
        if (bits == lens[k]) len_ok = true;
    }
    if (!len_ok) return false;

    /* Reject frames that continue with more valid bit pairs (they belong to a
     * longer variant we do not support, e.g. NEC42). */
    if (i + 1 < count && ir_near(t[i], sp->bit1_mark) &&
        (ir_near(t[i + 1], sp->bit1_space) || ir_near(t[i + 1], sp->bit0_space))) {
        return false;
    }

    *word_out = word;
    *bits_out = bits;
    return true;
}

static void ir_fill_parsed(triada_ir_signal_t* out, triada_ir_protocol_t p, uint32_t address,
                           uint32_t command, bool extended) {
    triada_ir_signal_init(out);
    out->type = TRIADA_IR_TYPE_PARSED;
    ir_strncpy(out->protocol, IR_PROTO_CAP, triada_ir_protocol_name(p), strlen(triada_ir_protocol_name(p)));
    out->address = address;
    out->command = command;
    out->has_extended = extended;
    out->frequency = (uint16_t)triada_ir_protocol_frequency_hz(p);
    out->duty_cycle = triada_ir_protocol_duty_cycle(p);
}

static bool ir_try_nec(const uint16_t* t, size_t count, triada_ir_signal_t* out) {
    static const uint8_t lens[1] = {32};
    uint32_t w;
    uint8_t bits;
    if (!ir_decode_pwm(t, count, &k_nec_spec, lens, 1, &w, &bits)) return false;

    uint32_t a = w & 0xFFu;
    uint32_t a_inv = (w >> 8) & 0xFFu;
    uint32_t c = (w >> 16) & 0xFFu;
    uint32_t c_inv = (w >> 24) & 0xFFu;
    if (a == (~a_inv & 0xFFu) && c == (~c_inv & 0xFFu)) {
        ir_fill_parsed(out, TRIADA_IR_PROTOCOL_NEC, a, c, false);
    } else {
        ir_fill_parsed(out, TRIADA_IR_PROTOCOL_NEC_EXT, w & 0xFFFFu, (w >> 16) & 0xFFFFu, true);
    }
    return true;
}

static bool ir_try_samsung(const uint16_t* t, size_t count, triada_ir_signal_t* out) {
    static const uint8_t lens[1] = {32};
    uint32_t w;
    uint8_t bits;
    if (!ir_decode_pwm(t, count, &k_samsung_spec, lens, 1, &w, &bits)) return false;

    uint32_t a1 = w & 0xFFu;
    uint32_t a2 = (w >> 8) & 0xFFu;
    uint32_t c = (w >> 16) & 0xFFu;
    uint32_t c_inv = (w >> 24) & 0xFFu;
    if (a1 != a2 || c != (~c_inv & 0xFFu)) return false;
    ir_fill_parsed(out, TRIADA_IR_PROTOCOL_SAMSUNG32, a1, c, false);
    return true;
}

static bool ir_try_sirc(const uint16_t* t, size_t count, triada_ir_signal_t* out) {
    static const uint8_t lens[3] = {12, 15, 20};
    uint32_t w;
    uint8_t bits;
    if (!ir_decode_pwm(t, count, &k_sirc_spec, lens, 3, &w, &bits)) return false;

    triada_ir_protocol_t p = (bits == 12)   ? TRIADA_IR_PROTOCOL_SIRC12
                             : (bits == 15) ? TRIADA_IR_PROTOCOL_SIRC15
                                            : TRIADA_IR_PROTOCOL_SIRC20;
    uint32_t mask = (bits == 12) ? 0x1Fu : (bits == 15) ? 0xFFu : 0x1FFFu;
    ir_fill_parsed(out, p, (w >> 7) & mask, w & 0x7Fu, false);
    return true;
}

/* RC5/RC5X: expand durations into T-sized half-bit levels, then read the 14
 * stored bits. With the leading space stripped, bit k (k>=1) lives at half
 * indices 2k-1/2k; the final bit may be missing its second half when the
 * encoder dropped the trailing space (then bit 13 is the inversion of the
 * last observed half). */
static bool ir_try_rc5(const uint16_t* t, size_t count, triada_ir_signal_t* out) {
    uint8_t h[64];
    size_t n = 0;
    for (size_t i = 0; i < count && n < 64; ++i) {
        int units;
        if (ir_near(t[i], IR_RC5_T)) {
            units = 1;
        } else if (ir_near(t[i], 2u * IR_RC5_T)) {
            units = 2;
        } else {
            break; /* frame terminator (gap) or alien duration */
        }
        uint8_t level = (i % 2 == 0) ? 1 : 0; /* list starts with a mark */
        for (int u = 0; u < units && n < 64; ++u) h[n++] = (uint8_t)level;
    }

    if (n < 26 || h[0] != 1) return false; /* S1 = 1, so the first half is a mark */

    bool b[14];
    b[0] = true; /* start bit */
    for (int k = 1; k <= 12; ++k) {
        if (h[2 * k - 1] == h[2 * k]) return false; /* mid-quant transition required */
        b[k] = h[2 * k] != 0;
    }
    if (n >= 27) {
        if (h[25] == h[26]) return false;
        b[13] = h[26] != 0;
    } else {
        b[13] = h[25] == 0;
    }

    uint32_t addr = 0;
    uint32_t cmd = 0;
    for (int i = 0; i < 5; ++i) addr |= (uint32_t)(b[3 + i] ? 1 : 0) << (4 - i);
    for (int i = 0; i < 6; ++i) cmd |= (uint32_t)(b[8 + i] ? 1 : 0) << (5 - i);

    bool extended = !b[1]; /* S2 = 0 -> RC5X */
    ir_fill_parsed(out, extended ? TRIADA_IR_PROTOCOL_RC5X : TRIADA_IR_PROTOCOL_RC5, addr, cmd,
                   extended);
    return true;
}

/* RC6 mode 0: leader 6T/2T, then T-sized half-bit levels (toggle quant is 2T
 * per half). Bit k uses its first half as the value (no inversion). Unit
 * offsets: quants 0..3 at 2k, toggle at 8 (four units), quants 5..20 at 2k+2. */
static bool ir_try_rc6(const uint16_t* t, size_t count, triada_ir_signal_t* out) {
    if (count < 2) return false;
    if (!ir_near(t[0], IR_RC6_PRE_MARK) || !ir_near(t[1], IR_RC6_PRE_SPACE)) return false;

    uint8_t h[96];
    size_t n = 0;
    for (size_t i = 2; i < count && n < 96; ++i) {
        int units;
        if (ir_near(t[i], IR_RC6_T)) {
            units = 1;
        } else if (ir_near(t[i], 2u * IR_RC6_T)) {
            units = 2;
        } else if (ir_near(t[i], 3u * IR_RC6_T)) {
            units = 3;
        } else {
            break;
        }
        uint8_t level = ((i - 2) % 2 == 0) ? 1 : 0;
        for (int u = 0; u < units && n < 96; ++u) h[n++] = (uint8_t)level;
    }

    if (n < 43 || h[0] != 1) return false; /* start bit = 1 -> first half is a mark */

    bool b[21];
    for (int k = 0; k <= 20; ++k) {
        size_t off = (k < 4) ? (size_t)(2 * k) : (k == 4) ? 8u : (size_t)(2 * k + 2);
        bool h1 = h[off] != 0;
        bool h2;
        if (k == 4) {
            /* toggle: two half-quants of two units each */
            if (n < 12) return false;
            if (h[8] != h[9] || h[10] != h[11] || h[8] == h[10]) return false;
            b[k] = h1;
            continue;
        }
        h2 = (n > off + 1) ? (h[off + 1] != 0) : false; /* missing trailing half = space */
        if (h1 == h2) return false;
        b[k] = h1;
    }

    /* mode bits must be 000 (only mode 0 supported, like Flipper) */
    if (b[1] || b[2] || b[3]) return false;

    uint32_t addr = 0;
    uint32_t cmd = 0;
    for (int i = 0; i < 8; ++i) addr |= (uint32_t)(b[5 + i] ? 1 : 0) << (7 - i);
    for (int i = 0; i < 8; ++i) cmd |= (uint32_t)(b[13 + i] ? 1 : 0) << (7 - i);

    ir_fill_parsed(out, TRIADA_IR_PROTOCOL_RC6, addr, cmd, false);
    return true;
}

bool triada_ir_decode(const uint16_t* timings_us, size_t count, triada_ir_signal_t* out) {
    if (!out) return false;
    triada_ir_signal_init(out);
    if (!timings_us || count == 0) return false;

    if (ir_try_nec(timings_us, count, out)) return true;
    if (ir_try_samsung(timings_us, count, out)) return true;
    if (ir_try_sirc(timings_us, count, out)) return true;
    if (ir_try_rc5(timings_us, count, out)) return true;
    if (ir_try_rc6(timings_us, count, out)) return true;

    if (!triada_ir_signal_set_raw(out, timings_us, count, 38000, 0.33f)) return false;
    return true;
}

/* ------------------------------------------------------------------ */
/* Flipper .ir file parsing                                            */
/* ------------------------------------------------------------------ */

typedef struct {
    const char* s;
    size_t len;
} ir_line_t;

static bool ir_next_line(const char** cur, const char* end, ir_line_t* line) {
    if (*cur >= end) return false;
    const char* nl = memchr(*cur, '\n', (size_t)(end - *cur));
    const char* lend = nl ? nl : end;
    line->s = *cur;
    line->len = (size_t)(lend - *cur);
    *cur = nl ? nl + 1 : end;
    /* strip CR and trailing whitespace, then leading whitespace */
    while (line->len > 0 &&
           (line->s[line->len - 1] == '\r' || line->s[line->len - 1] == ' ' ||
            line->s[line->len - 1] == '\t')) {
        --line->len;
    }
    while (line->len > 0 && ir_is_sep(line->s[0])) {
        ++line->s;
        --line->len;
    }
    return true;
}

/* Parse "04 00 00 00" style little-endian hex byte lists (at least 4 bytes,
 * the first four are used - Flipper parity). */
static bool ir_parse_hex_u32(const char* s, size_t len, uint32_t* out) {
    ir_tok_t tk = {s, len, 0};
    uint32_t value = 0;
    size_t bytes = 0;
    const char* tok;
    size_t tok_len;
    while (ir_tok_next(&tk, &tok, &tok_len)) {
        if (tok_len == 0 || tok_len > 2) return false;
        int hi = ir_hexval(tok[0]);
        int lo = (tok_len == 2) ? ir_hexval(tok[1]) : 0;
        if (hi < 0 || lo < 0) return false;
        uint32_t byte = (uint32_t)((hi << 4) | lo);
        if (bytes < 4) value |= byte << (8 * bytes);
        ++bytes;
    }
    if (bytes < 4) return false;
    *out = value;
    return true;
}

/* Parse the raw "data:" line into a malloc'd uint16 array; values above
 * 65535 (large inter-frame gaps in Flipper dumps) are clamped. */
static bool ir_parse_data(const char* s, size_t len, uint16_t** out_arr, size_t* out_n) {
    uint16_t* arr = malloc(TRIADA_IR_MAX_RAW_TIMINGS * sizeof(uint16_t));
    if (!arr) return false;
    ir_tok_t tk = {s, len, 0};
    size_t n = 0;
    const char* tok;
    size_t tok_len;
    while (ir_tok_next(&tk, &tok, &tok_len)) {
        uint32_t v;
        if (!ir_parse_u32(tok, tok_len, &v)) {
            free(arr);
            return false;
        }
        if (n >= TRIADA_IR_MAX_RAW_TIMINGS) {
            free(arr);
            return false;
        }
        arr[n++] = (v > 65535u) ? 65535u : (uint16_t)v;
    }
    if (n == 0) {
        free(arr);
        return false;
    }
    *out_arr = arr;
    *out_n = n;
    return true;
}

/* Parse a float value (bounded token -> local NUL-terminated copy). */
static bool ir_parse_float(const char* s, size_t len, float* out) {
    if (len == 0 || len > 31) return false;
    char tmp[32];
    memcpy(tmp, s, len);
    tmp[len] = '\0';
    char* endp = NULL;
    double v = strtod(tmp, &endp);
    if (endp == tmp) return false;
    *out = (float)v;
    return true;
}

/* Validate and finalize the accumulated entry; returns true when stored. */
static bool ir_finalize(triada_ir_signal_t* cur, bool has_proto, bool has_addr, bool has_cmd,
                        bool has_freq, bool has_duty, triada_ir_signal_t* out, size_t max,
                        size_t* stored, size_t* skipped) {
    bool ok = false;
    if (cur->type == TRIADA_IR_TYPE_PARSED) {
        triada_ir_protocol_t p = has_proto ? triada_ir_protocol_by_name(cur->protocol)
                                           : TRIADA_IR_PROTOCOL_UNKNOWN;
        if (p != TRIADA_IR_PROTOCOL_UNKNOWN && p != TRIADA_IR_PROTOCOL_RAW && has_addr &&
            has_cmd) {
            /* canonicalize the name (e.g. "Sony" -> "SIRC") and flags */
            const char* canon = triada_ir_protocol_name(p);
            ir_strncpy(cur->protocol, IR_PROTO_CAP, canon, strlen(canon));
            cur->has_extended =
                (p == TRIADA_IR_PROTOCOL_NEC_EXT || p == TRIADA_IR_PROTOCOL_RC5X);
            if (*stored < max) {
                out[(*stored)++] = *cur;
            } else {
                triada_ir_signal_free(cur); /* buffer full: drop the entry */
            }
            ok = true;
        }
    } else if (cur->type == TRIADA_IR_TYPE_RAW) {
        if (cur->raw && cur->raw_count > 0) {
            if (!has_freq) cur->frequency = 38000;
            if (!has_duty) cur->duty_cycle = 0.33f;
            ir_strncpy(cur->protocol, IR_PROTO_CAP, "RAW", 3);
            cur->has_extended = false;
            if (*stored < max) {
                out[(*stored)++] = *cur;
            } else {
                triada_ir_signal_free(cur);
            }
            ok = true;
        }
    }
    if (!ok) {
        if (skipped) ++(*skipped);
        triada_ir_signal_free(cur);
    }
    triada_ir_signal_init(cur);
    return ok;
}

size_t triada_ir_file_parse_ex(const char* text, size_t len, triada_ir_signal_t* out, size_t max,
                               size_t* skipped) {
    if (skipped) *skipped = 0;
    if (!text || !out || max == 0) return 0;

    size_t stored = 0;
    size_t skipped_local = 0;
    bool header_type = false;
    bool header_ver = false;
    bool header_ok = false;
    bool cur_active = false;
    bool has_proto = false;
    bool has_addr = false;
    bool has_cmd = false;
    bool has_freq = false;
    bool has_duty = false;
    triada_ir_signal_t cur;
    triada_ir_signal_init(&cur);

    const char* pos = text;
    const char* end = text + len;
    ir_line_t ln;

    while (ir_next_line(&pos, end, &ln)) {
        if (ln.len == 0 || ln.s[0] == '#') continue;

        const char* colon = memchr(ln.s, ':', ln.len);
        if (!colon) continue;

        const char* key = ln.s;
        size_t key_len = (size_t)(colon - ln.s);
        ir_trim(&key, &key_len);
        const char* val = colon + 1;
        size_t val_len = (size_t)((ln.s + ln.len) - val);
        ir_trim(&val, &val_len);

        if (ir_ieq_n(key, key_len, "Filetype")) {
            header_type = ir_ieq_n(val, val_len, "IR signals file") ||
                          ir_ieq_n(val, val_len, "IR library file");
        } else if (ir_ieq_n(key, key_len, "Version")) {
            header_ver = ir_ieq_n(val, val_len, "1");
        } else if (ir_ieq_n(key, key_len, "name")) {
            if (!header_ok) {
                header_ok = header_type && header_ver;
                if (!header_ok) break; /* not a valid .ir image */
            }
            if (cur_active) {
                ir_finalize(&cur, has_proto, has_addr, has_cmd, has_freq, has_duty, out, max,
                            &stored, &skipped_local);
            }
            triada_ir_signal_init(&cur);
            has_proto = has_addr = has_cmd = has_freq = has_duty = false;
            ir_strncpy(cur.name, IR_NAME_CAP, val, val_len);
            cur_active = true;
        } else if (cur_active && ir_ieq_n(key, key_len, "type")) {
            if (ir_ieq_n(val, val_len, "parsed")) {
                cur.type = TRIADA_IR_TYPE_PARSED;
            } else if (ir_ieq_n(val, val_len, "raw")) {
                cur.type = TRIADA_IR_TYPE_RAW;
            } else {
                cur.type = (triada_ir_type_t)-1; /* unknown -> entry skipped */
            }
        } else if (cur_active && ir_ieq_n(key, key_len, "protocol")) {
            ir_strncpy(cur.protocol, IR_PROTO_CAP, val, val_len);
            has_proto = true;
        } else if (cur_active && ir_ieq_n(key, key_len, "address")) {
            has_addr = ir_parse_hex_u32(val, val_len, &cur.address);
        } else if (cur_active && ir_ieq_n(key, key_len, "command")) {
            has_cmd = ir_parse_hex_u32(val, val_len, &cur.command);
        } else if (cur_active && ir_ieq_n(key, key_len, "frequency")) {
            uint32_t f = 0;
            has_freq = ir_parse_u32(val, val_len, &f);
            if (has_freq) cur.frequency = (f > 65535u) ? 65535u : (uint16_t)f;
        } else if (cur_active && ir_ieq_n(key, key_len, "duty_cycle")) {
            has_duty = ir_parse_float(val, val_len, &cur.duty_cycle);
            if (has_duty && (cur.duty_cycle <= 0.0f || cur.duty_cycle > 1.0f)) {
                cur.duty_cycle = 0.33f;
            }
        } else if (cur_active && ir_ieq_n(key, key_len, "data")) {
            uint16_t* arr = NULL;
            size_t n = 0;
            if (ir_parse_data(val, val_len, &arr, &n)) {
                free(cur.raw);
                cur.raw = arr;
                cur.raw_count = n;
            }
        }
        /* unknown keys are ignored (Flipper parity) */
    }

    if (cur_active) {
        ir_finalize(&cur, has_proto, has_addr, has_cmd, has_freq, has_duty, out, max, &stored,
                    &skipped_local);
    }

    if (skipped) *skipped = skipped_local;
    return stored;
}

size_t triada_ir_file_parse(const char* text, size_t len, triada_ir_signal_t* out, size_t max) {
    return triada_ir_file_parse_ex(text, len, out, max, NULL);
}

triada_ir_signal_t* triada_ir_file_parse_alloc(const char* text, size_t len, size_t* count) {
    if (count) *count = 0;
    if (!text || !count) return NULL;

    size_t cap = 8;
    for (;;) {
        triada_ir_signal_t* arr = malloc(cap * sizeof(triada_ir_signal_t));
        if (!arr) return NULL;
        for (size_t i = 0; i < cap; ++i) triada_ir_signal_init(&arr[i]);
        size_t n = triada_ir_file_parse(text, len, arr, cap);
        if (n < cap) {
            if (n == 0) {
                for (size_t i = 0; i < cap; ++i) triada_ir_signal_free(&arr[i]);
                free(arr);
                return NULL;
            }
            *count = n;
            return arr;
        }
        /* array exactly filled: maybe more entries follow -> retry larger */
        for (size_t i = 0; i < n; ++i) triada_ir_signal_free(&arr[i]);
        free(arr);
        cap *= 2;
        if (cap > 4096) return NULL; /* absurd file, refuse */
    }
}

/* ------------------------------------------------------------------ */
/* IR library scanning (universal remotes)                             */
/* ------------------------------------------------------------------ */

size_t triada_ir_lib_find(const char* text, size_t len, const char* name, size_t* offsets,
                          size_t max) {
    if (!text || !name || name[0] == '\0') return 0;
    size_t name_len = strlen(name);
    size_t found = 0;
    bool header_type = false;
    bool header_ver = false;
    bool header_ok = false;

    const char* pos = text;
    const char* end = text + len;
    ir_line_t ln;
    while (ir_next_line(&pos, end, &ln)) {
        if (ln.len == 0 || ln.s[0] == '#') continue;
        const char* colon = memchr(ln.s, ':', ln.len);
        if (!colon) continue;
        const char* key = ln.s;
        size_t key_len = (size_t)(colon - ln.s);
        ir_trim(&key, &key_len);
        const char* val = colon + 1;
        size_t val_len = (size_t)((ln.s + ln.len) - val);
        ir_trim(&val, &val_len);

        if (ir_ieq_n(key, key_len, "Filetype")) {
            header_type = ir_ieq_n(val, val_len, "IR signals file") ||
                          ir_ieq_n(val, val_len, "IR library file");
        } else if (ir_ieq_n(key, key_len, "Version")) {
            header_ver = ir_ieq_n(val, val_len, "1");
        } else if (ir_ieq_n(key, key_len, "name")) {
            if (!header_ok) {
                header_ok = header_type && header_ver;
                if (!header_ok) break;
            }
            if (val_len == name_len && memcmp(val, name, name_len) == 0) {
                if (offsets && found < max) offsets[found] = (size_t)(ln.s - text);
                ++found;
            }
        }
    }
    return found;
}

bool triada_ir_lib_read(const char* text, size_t len, size_t offset, triada_ir_signal_t* out) {
    if (!text || !out || offset >= len) return false;
    triada_ir_signal_init(out);

    triada_ir_signal_t cur;
    triada_ir_signal_init(&cur);
    bool cur_active = false;
    bool has_proto = false;
    bool has_addr = false;
    bool has_cmd = false;
    bool has_freq = false;
    bool has_duty = false;

    const char* pos = text + offset;
    const char* end = text + len;
    ir_line_t ln;
    while (ir_next_line(&pos, end, &ln)) {
        if (ln.len == 0 || ln.s[0] == '#') continue;
        const char* colon = memchr(ln.s, ':', ln.len);
        if (!colon) continue;
        const char* key = ln.s;
        size_t key_len = (size_t)(colon - ln.s);
        ir_trim(&key, &key_len);
        const char* val = colon + 1;
        size_t val_len = (size_t)((ln.s + ln.len) - val);
        ir_trim(&val, &val_len);

        if (ir_ieq_n(key, key_len, "name")) {
            if (cur_active) break; /* next entry starts here */
            ir_strncpy(cur.name, IR_NAME_CAP, val, val_len);
            cur_active = true;
        } else if (cur_active && ir_ieq_n(key, key_len, "type")) {
            if (ir_ieq_n(val, val_len, "parsed")) {
                cur.type = TRIADA_IR_TYPE_PARSED;
            } else if (ir_ieq_n(val, val_len, "raw")) {
                cur.type = TRIADA_IR_TYPE_RAW;
            } else {
                cur.type = (triada_ir_type_t)-1;
            }
        } else if (cur_active && ir_ieq_n(key, key_len, "protocol")) {
            ir_strncpy(cur.protocol, IR_PROTO_CAP, val, val_len);
            has_proto = true;
        } else if (cur_active && ir_ieq_n(key, key_len, "address")) {
            has_addr = ir_parse_hex_u32(val, val_len, &cur.address);
        } else if (cur_active && ir_ieq_n(key, key_len, "command")) {
            has_cmd = ir_parse_hex_u32(val, val_len, &cur.command);
        } else if (cur_active && ir_ieq_n(key, key_len, "frequency")) {
            uint32_t f = 0;
            has_freq = ir_parse_u32(val, val_len, &f);
            if (has_freq) cur.frequency = (f > 65535u) ? 65535u : (uint16_t)f;
        } else if (cur_active && ir_ieq_n(key, key_len, "duty_cycle")) {
            has_duty = ir_parse_float(val, val_len, &cur.duty_cycle);
            if (has_duty && (cur.duty_cycle <= 0.0f || cur.duty_cycle > 1.0f)) {
                cur.duty_cycle = 0.33f;
            }
        } else if (cur_active && ir_ieq_n(key, key_len, "data")) {
            uint16_t* arr = NULL;
            size_t n = 0;
            if (ir_parse_data(val, val_len, &arr, &n)) {
                free(cur.raw);
                cur.raw = arr;
                cur.raw_count = n;
            }
        }
    }
    if (!cur_active) return false;

    size_t stored = 0;
    size_t skipped = 0;
    if (!ir_finalize(&cur, has_proto, has_addr, has_cmd, has_freq, has_duty, out, 1, &stored,
                     &skipped) ||
        stored != 1) {
        triada_ir_signal_init(out);
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Universal remote catalogue (Momentum scenes/infrared_scene_universal_*) */
/* ------------------------------------------------------------------ */

static const char* const k_univ_btns_tv[] = {"Power", "Mute", "Vol_up", "Ch_next", "Vol_dn", "Ch_prev"};
static const char* const k_univ_btns_audio[] = {"Power", "Mute", "Play", "Pause",
                                                "Prev", "Next", "Vol_dn", "Vol_up"};
static const char* const k_univ_btns_projector[] = {"Power", "Mute", "Vol_up",
                                                    "Vol_dn", "Play", "Pause"};
static const char* const k_univ_btns_leds[] = {"Power_on", "Power_off", "Brightness_up",
                                               "Brightness_dn", "Red", "Green", "Blue", "White"};
static const char* const k_univ_btns_fan[] = {"Power", "Mode", "Speed_up",
                                              "Speed_dn", "Rotate", "Timer"};
static const char* const k_univ_btns_ac[] = {"Off", "Dh", "Cool_hi", "Heat_hi", "Cool_lo", "Heat_lo"};
static const char* const k_univ_btns_bluray[] = {"Power", "Eject", "Play", "Pause",
                                                 "Fast_ba", "Fast_fo", "Ok", "Subtitle"};
static const char* const k_univ_btns_monitor[] = {"POWER", "SOURCE", "MENU", "EXIT"};
static const char* const k_univ_btns_sign[] = {"POWER", "SOURCE", "PLAY", "STOP"};

#define IR_UNIV_CAT(file_, title_, arr_) \
    { file_, title_, sizeof(arr_) / sizeof((arr_)[0]), arr_ }

static const triada_ir_universal_category_t k_univ_categories[] = {
    IR_UNIV_CAT("tv.ir", "TVs", k_univ_btns_tv),
    IR_UNIV_CAT("audio.ir", "Audio", k_univ_btns_audio),
    IR_UNIV_CAT("projectors.ir", "Projectors", k_univ_btns_projector),
    IR_UNIV_CAT("leds.ir", "LEDs", k_univ_btns_leds),
    IR_UNIV_CAT("fans.ir", "Fans", k_univ_btns_fan),
    IR_UNIV_CAT("ac.ir", "ACs", k_univ_btns_ac),
    IR_UNIV_CAT("bluray_dvd.ir", "Blu-ray/DVD", k_univ_btns_bluray),
    IR_UNIV_CAT("monitor.ir", "Monitors", k_univ_btns_monitor),
    IR_UNIV_CAT("digital_sign.ir", "Digital Signs", k_univ_btns_sign),
};

#undef IR_UNIV_CAT

size_t triada_ir_universal_count(void) {
    return sizeof(k_univ_categories) / sizeof(k_univ_categories[0]);
}

const triada_ir_universal_category_t* triada_ir_universal_get(size_t index) {
    if (index >= triada_ir_universal_count()) return NULL;
    return &k_univ_categories[index];
}

/* ------------------------------------------------------------------ */
/* Flipper .ir file serialization                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    char* p;
    size_t left;
    bool ov;
} ir_wtr_t;

static void ir_w_mem(ir_wtr_t* w, const char* s, size_t len) {
    if (w->ov) return;
    if (len + 1 > w->left) { /* +1: always keep room for the final NUL */
        w->ov = true;
        return;
    }
    memcpy(w->p, s, len);
    w->p += len;
    w->left -= len;
}

static void ir_w_str(ir_wtr_t* w, const char* s) {
    ir_w_mem(w, s, strlen(s));
}

static void ir_w_u32(ir_wtr_t* w, uint32_t v) {
    char tmp[12];
    int k = snprintf(tmp, sizeof(tmp), "%u", (unsigned)v);
    if (k > 0) ir_w_mem(w, tmp, (size_t)k);
}

static void ir_w_hex2(ir_wtr_t* w, uint32_t byte) {
    static const char digits[] = "0123456789ABCDEF";
    char tmp[2] = {digits[(byte >> 4) & 0xFu], digits[byte & 0xFu]};
    ir_w_mem(w, tmp, 2);
}

/* Signal name sanitized to a single line, non-empty. */
static const char* ir_safe_name(const triada_ir_signal_t* sig, char* buf, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap && sig->name[n] != '\0' && sig->name[n] != '\n' && sig->name[n] != '\r') {
        buf[n] = sig->name[n];
        ++n;
    }
    buf[n] = '\0';
    if (n == 0) return "Signal";
    return buf;
}

size_t triada_ir_file_serialize(const triada_ir_signal_t* sigs, size_t count, char* out,
                                size_t cap) {
    if (!out || cap == 0) return 0;
    if (!sigs && count > 0) return 0;
    ir_wtr_t w = {out, cap, false};

    ir_w_str(&w, "Filetype: IR signals file\nVersion: 1\n");

    if (sigs) {
        for (size_t i = 0; i < count; ++i) {
            const triada_ir_signal_t* sig = &sigs[i];
            if (!sig) continue;
            char name_buf[IR_NAME_CAP];
            const char* name = ir_safe_name(sig, name_buf, IR_NAME_CAP);

            if (sig->type == TRIADA_IR_TYPE_PARSED) {
                triada_ir_protocol_t p = triada_ir_protocol_by_name(sig->protocol);
                if (p == TRIADA_IR_PROTOCOL_UNKNOWN || p == TRIADA_IR_PROTOCOL_RAW) continue;
                ir_w_str(&w, "#\nname: ");
                ir_w_str(&w, name);
                ir_w_str(&w, "\ntype: parsed\nprotocol: ");
                ir_w_str(&w, triada_ir_protocol_name(p));
                ir_w_str(&w, "\naddress: ");
                for (int b = 0; b < 4; ++b) {
                    if (b) ir_w_str(&w, " ");
                    ir_w_hex2(&w, (sig->address >> (8 * b)) & 0xFFu);
                }
                ir_w_str(&w, "\ncommand: ");
                for (int b = 0; b < 4; ++b) {
                    if (b) ir_w_str(&w, " ");
                    ir_w_hex2(&w, (sig->command >> (8 * b)) & 0xFFu);
                }
                ir_w_str(&w, "\n");
            } else if (sig->type == TRIADA_IR_TYPE_RAW) {
                if (!sig->raw || sig->raw_count == 0) continue;
                ir_w_str(&w, "#\nname: ");
                ir_w_str(&w, name);
                ir_w_str(&w, "\ntype: raw\nfrequency: ");
                ir_w_u32(&w, sig->frequency);
                {
                    char tmp[32];
                    int k = snprintf(tmp, sizeof(tmp), "%.6f", (double)sig->duty_cycle);
                    if (k > 0) {
                        ir_w_str(&w, "\nduty_cycle: ");
                        ir_w_mem(&w, tmp, (size_t)k);
                    }
                }
                ir_w_str(&w, "\ndata:");
                for (size_t j = 0; j < sig->raw_count; ++j) {
                    ir_w_str(&w, " ");
                    ir_w_u32(&w, sig->raw[j]);
                }
                ir_w_str(&w, "\n");
            }
            if (w.ov) break;
        }
    }

    if (w.ov) return 0;
    *w.p = '\0';
    return (size_t)(w.p - out);
}
