/* Static OOK protocol pack: CAME (12/24-bit), Nice FLO (12..24-bit),
 * GateTX (24-bit) and Linear (10-bit).
 *
 * Timings and frame shapes follow the public Flipper Zero Sub-GHz protocol
 * definitions (lib/subghz/protocols/{came,nice_flo,gate_tx,linear}.c) so that
 * .sub files and captured signals stay interoperable; this is an original
 * C11 implementation.
 *
 *   CAME       TE 320 us, long 640 us, LOW header 47*TE (12-bit) / 76*TE (24),
 *              HIGH start TE, bits MSB-first: 1 = LOW long + HIGH short,
 *              0 = LOW short + HIGH long.
 *   Nice FLO   TE 700 us, long 1400 us, LOW header 36*TE, HIGH start TE,
 *              same bit coding; 12..24 bits.
 *   GateTX     TE 350 us, long 700 us, LOW header 49*TE, HIGH start 2*TE,
 *              same bit coding; 24 bits.
 *   Linear     TE 500 us, long 1500 us, no header: 10 bits MSB-first starting
 *              at HIGH (1 = HIGH long + LOW short, 0 = HIGH short + LOW long),
 *              the last bit's LOW is the frame gap (42*TE for 1, 44*TE for 0).
 *
 * Duration lists follow the component convention: element i has level
 * first_level XOR (i & 1), 0 = carrier off. */

#include "triada_subghz_internal.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Protocol table                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    const char* name;
    uint16_t default_te;
} sg_proto_desc_t;

static const sg_proto_desc_t k_proto[SG_PROTO_COUNT] = {
    {"Princeton", 390},
    {"CAME", 320},
    {"Nice FLO", 700},
    {"GateTX", 350},
    {"Linear", 500},
};

static bool sg_ieq(const char* a, const char* b) {
    if (a == NULL || b == NULL) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') {
            ca = (char)(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = (char)(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
    }
    return *a == '\0' && *b == '\0';
}

sg_proto_id_t sg_proto_by_name(const char* name) {
    if (name == NULL || name[0] == '\0') {
        return SG_PROTO_UNKNOWN;
    }
    for (int i = 0; i < SG_PROTO_COUNT; i++) {
        if (sg_ieq(name, k_proto[i].name)) {
            return (sg_proto_id_t)i;
        }
    }
    return SG_PROTO_UNKNOWN;
}

const char* sg_proto_name(sg_proto_id_t id) {
    if (id < 0 || id >= SG_PROTO_COUNT) {
        return "Unknown";
    }
    return k_proto[id].name;
}

bool triada_subghz_protocol_static(const char* name) {
    return sg_proto_by_name(name) != SG_PROTO_UNKNOWN;
}

uint16_t sg_proto_default_te(sg_proto_id_t id) {
    if (id < 0 || id >= SG_PROTO_COUNT) {
        return 0;
    }
    return k_proto[id].default_te;
}

bool sg_proto_bits_ok(sg_proto_id_t id, uint8_t bits) {
    switch (id) {
    case SG_PROTO_PRINCETON:
        return bits >= 1u && bits <= 32u;
    case SG_PROTO_CAME:
        return bits == 12u || bits == 24u;
    case SG_PROTO_NICE_FLO:
        return bits >= 12u && bits <= 24u;
    case SG_PROTO_GATETX:
        return bits == 24u;
    case SG_PROTO_LINEAR:
        return bits == 10u;
    default:
        return false;
    }
}

/* ------------------------------------------------------------------ */
/* Frame builders                                                       */
/* ------------------------------------------------------------------ */

static uint32_t sg_mask_bits(uint32_t key, uint8_t bits) {
    return (bits >= 32u) ? key : (key & ((1u << bits) - 1u));
}

/* CAME / Nice FLO / GateTX: [LOW header][HIGH start] + bit pairs
 * (1: LOW long, HIGH short; 0: LOW short, HIGH long). Returns count or 0. */
static size_t sg_build_pwm2(uint32_t key, uint8_t bits, uint16_t te, uint16_t te_long,
                            uint16_t header_te, uint16_t start_high, uint16_t* out, size_t cap) {
    size_t need = 2u + 2u * (size_t)bits;
    if (out == NULL || cap < need || header_te == 0u || start_high == 0u) {
        return 0;
    }
    if ((uint32_t)te * (uint32_t)header_te > 65535u) {
        return 0;
    }
    uint32_t k = sg_mask_bits(key, bits);
    size_t n = 0;
    out[n++] = (uint16_t)((uint32_t)te * header_te);
    out[n++] = start_high;
    for (int i = (int)bits - 1; i >= 0; i--) {
        if (((k >> (uint32_t)i) & 1u) != 0u) {
            out[n++] = te_long;
            out[n++] = te;
        } else {
            out[n++] = te;
            out[n++] = te_long;
        }
    }
    return n;
}

static size_t sg_build_linear(uint32_t key, uint16_t* out, size_t cap) {
    /* 1 us LOW prefix so the list starts at LOW, then HIGH/LOW pairs; the
     * last bit is followed by the 42*TE / 44*TE frame gap. */
    size_t need = 1u + 2u * 10u;
    if (out == NULL || cap < need) {
        return 0;
    }
    const uint16_t te_short = 500u;
    const uint16_t te_long = 1500u;
    uint32_t k = sg_mask_bits(key, 10u);
    size_t n = 0;
    out[n++] = 1u; /* LOW prefix */
    for (int i = 9; i >= 1; i--) {
        if (((k >> (uint32_t)i) & 1u) != 0u) {
            out[n++] = te_long;
            out[n++] = te_short;
        } else {
            out[n++] = te_short;
            out[n++] = te_long;
        }
    }
    /* bit 0 + frame gap */
    if ((k & 1u) != 0u) {
        out[n++] = te_long;
        out[n++] = (uint16_t)(te_short * 42u); /* 21000 */
    } else {
        out[n++] = te_short;
        out[n++] = (uint16_t)(te_short * 44u); /* 22000 */
    }
    return n;
}

static size_t sg_build_princeton(uint32_t key, uint8_t bits, uint16_t te, uint16_t* out,
                                 size_t cap) {
    /* Same on-air frame as Flipper's Princeton encoder: bits MSB-first
     * (1 = HIGH 3*TE + LOW TE, 0 = HIGH TE + LOW 3*TE) followed by the pilot
     * (HIGH TE + LOW guard) with guard = 30*TE. A 1 us LOW prefix makes the
     * list start at LOW without changing the waveform. */
    if (te == 0u) {
        te = 390u;
    }
    size_t need = 3u + 2u * (size_t)bits;
    if (out == NULL || cap < need || (uint32_t)te * 30u > 65535u) {
        return 0;
    }
    uint32_t k = sg_mask_bits(key, bits);
    size_t n = 0;
    out[n++] = 1u; /* LOW prefix */
    for (int i = (int)bits - 1; i >= 0; i--) {
        if (((k >> (uint32_t)i) & 1u) != 0u) {
            out[n++] = (uint16_t)((uint32_t)te * 3u);
            out[n++] = te;
        } else {
            out[n++] = te;
            out[n++] = (uint16_t)((uint32_t)te * 3u);
        }
    }
    out[n++] = te;                             /* pilot HIGH */
    out[n++] = (uint16_t)((uint32_t)te * 30u); /* pilot LOW / guard */
    return n;
}

size_t triada_subghz_signal_build(const triada_subghz_signal_t* sig, uint16_t* out_us, size_t cap) {
    if (sig == NULL || out_us == NULL) {
        return 0;
    }
    if (sig->raw) {
        if (sig->raw_data == NULL || sig->raw_count == 0u) {
            return 0;
        }
        size_t prefix = (sig->raw_first_level == 1u) ? 1u : 0u;
        if (sig->raw_count > cap || cap - sig->raw_count < prefix) {
            return 0;
        }
        size_t n = 0;
        if (prefix != 0u) {
            out_us[n++] = 1u;
        }
        memcpy(out_us + n, sig->raw_data, sig->raw_count * sizeof(uint16_t));
        return n + sig->raw_count;
    }
    sg_proto_id_t id = sg_proto_by_name(sig->protocol);
    if (id == SG_PROTO_UNKNOWN || !sg_proto_bits_ok(id, sig->bit)) {
        return 0;
    }
    switch (id) {
    case SG_PROTO_CAME:
        return sg_build_pwm2(sig->key, sig->bit, 320u, 640u, sig->bit == 12u ? 47u : 76u, 320u,
                             out_us, cap);
    case SG_PROTO_NICE_FLO:
        return sg_build_pwm2(sig->key, sig->bit, 700u, 1400u, 36u, 700u, out_us, cap);
    case SG_PROTO_GATETX:
        return sg_build_pwm2(sig->key, sig->bit, 350u, 700u, 49u, 700u, out_us, cap);
    case SG_PROTO_LINEAR:
        return sg_build_linear(sig->key, out_us, cap);
    case SG_PROTO_PRINCETON:
        return sg_build_princeton(sig->key, sig->bit, sig->te, out_us, cap);
    default:
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* Analyzer: CAME / Nice FLO / GateTX (low-first 2T PWM)                */
/* ------------------------------------------------------------------ */

static uint8_t sg_anz_level(uint8_t first_level, size_t i) {
    return (uint8_t)((first_level ^ (i & 1u)) & 1u);
}

/* Robust TE candidates: cluster the HIGH pulse widths instead of anchoring on
 * the single shortest pulse. Real CC1101 captures often contain a few narrow
 * glitch spikes (50..150 us) that are much shorter than any real pulse; a
 * plain min() anchor then discards every genuine pulse and the analyzer
 * silently misses the signal. Each cluster center (ranked by population)
 * contributes c, c/2 and c/3 so protocols whose HIGH side only carries long
 * pulses (all-zero/all-one keys) still get their base TE. */
#define SG_ANZ_TE_CLUSTERS 24u
#define SG_ANZ_TE_MAX_OUT 16u

size_t sg_anz_te_candidates(const uint16_t* d, size_t count, uint8_t fl, uint32_t* out,
                            size_t max) {
    if (d == NULL || out == NULL || max == 0u) {
        return 0u;
    }
    if (max > SG_ANZ_TE_MAX_OUT) {
        max = SG_ANZ_TE_MAX_OUT;
    }
    struct {
        uint32_t sum;
        uint32_t cnt;
        uint32_t center;
    } cl[SG_ANZ_TE_CLUSTERS];
    memset(cl, 0, sizeof(cl));
    size_t ncl = 0;
    for (size_t i = 0; i < count; i++) {
        if (sg_anz_level(fl, i) != 1u) {
            continue;
        }
        const uint32_t v = d[i];
        if (v < 40u || v > 4500u) {
            continue;
        }
        size_t best = ncl;
        uint32_t bestd = 0xFFFFFFFFu;
        for (size_t k = 0; k < ncl; k++) {
            const uint32_t c = cl[k].center;
            const uint32_t dd = (v > c) ? v - c : c - v;
            if (dd * 8u <= c && dd < bestd) {
                best = k;
                bestd = dd;
            }
        }
        if (best < ncl) {
            cl[best].sum += v;
            cl[best].cnt++;
            cl[best].center = cl[best].sum / cl[best].cnt;
        } else if (ncl < SG_ANZ_TE_CLUSTERS) {
            cl[ncl].sum = v;
            cl[ncl].cnt = 1u;
            cl[ncl].center = v;
            ncl++;
        }
    }
    if (ncl == 0u) {
        return 0u;
    }
    /* Jittered pulses of one width can land in adjacent clusters. Merge any
     * two clusters whose centers are within 1.4x (well below the 2x / 3x
     * pulse ratios of the protocols) until stable. */
    bool merged = true;
    while (merged && ncl > 1u) {
        merged = false;
        for (size_t i = 0; i < ncl && !merged; i++) {
            for (size_t j = i + 1u; j < ncl; j++) {
                const uint32_t a = cl[i].center, b = cl[j].center;
                const uint32_t lo = (a < b) ? a : b;
                const uint32_t hi = (a < b) ? b : a;
                if ((uint64_t)hi * 10u <= (uint64_t)lo * 14u) {
                    cl[i].sum += cl[j].sum;
                    cl[i].cnt += cl[j].cnt;
                    cl[i].center = cl[i].sum / cl[i].cnt;
                    cl[j] = cl[ncl - 1u];
                    ncl--;
                    merged = true;
                    break;
                }
            }
        }
    }
    for (size_t i = 0; i < ncl; i++) {
        size_t b = i;
        for (size_t j = i + 1u; j < ncl; j++) {
            if (cl[j].cnt > cl[b].cnt) {
                b = j;
            }
        }
        if (b != i) {
            const uint32_t s = cl[i].sum, c = cl[i].cnt, ce = cl[i].center;
            cl[i] = cl[b];
            cl[b].sum = s;
            cl[b].cnt = c;
            cl[b].center = ce;
        }
    }
    uint32_t tmp[48];
    size_t nt = 0;
    for (size_t k = 0; k < ncl && k < 12u; k++) {
        const uint32_t c = cl[k].center;
        for (uint32_t div = 1u; div <= 3u; div++) {
            const uint32_t v = c / div;
            if (v >= 60u && v <= 1500u && nt < (sizeof(tmp) / sizeof(tmp[0]))) {
                tmp[nt++] = v;
            }
        }
    }
    /* Ascending order: the base width (shortest pulses) is tried first. A
     * candidate derived from the long-pulse cluster (c/2, c/3) must never
     * preempt the genuine short-pulse width. */
    for (size_t i = 1; i < nt; i++) {
        const uint32_t v = tmp[i];
        size_t j = i;
        while (j > 0u && tmp[j - 1u] > v) {
            tmp[j] = tmp[j - 1u];
            j--;
        }
        tmp[j] = v;
    }
    size_t n = 0;
    for (size_t i = 0; i < nt && n < max; i++) {
        const uint32_t v = tmp[i];
        if (n > 0u && v * 10u <= out[n - 1u] * 11u) {
            continue; /* within +10% of the previous candidate */
        }
        out[n++] = v;
    }
    return n;
}

static bool sg_anz_in_10ths(uint32_t v, uint32_t te, uint32_t lo10, uint32_t hi10) {
    return v * 10u >= te * lo10 && v * 10u <= te * hi10;
}

static bool sg_anz_try_2t(const uint16_t* d, size_t count, uint8_t fl, uint32_t te,
                          triada_subghz_analysis_t* out) {
    if (te < 240u || te > 900u) {
        return false;
    }
    bool have = false;
    uint32_t key0 = 0;
    uint8_t bits0 = 0;
    uint8_t rep = 0;
    const char* proto0 = NULL;
    uint8_t hdr_r0 = 0;

    size_t i = 0;
    while (i + 3u < count) {
        if (sg_anz_level(fl, i) != 0u || (uint32_t)d[i] < 28u * te) {
            i++;
            continue;
        }
        if (sg_anz_level(fl, i + 1u) != 1u) {
            i++;
            continue;
        }
        uint32_t hdr = d[i];
        uint32_t start = d[i + 1u];
        if (!sg_anz_in_10ths(start, te, 6u, 26u)) {
            i++;
            continue;
        }

        uint32_t key = 0;
        uint8_t nbits = 0;
        bool ok = true;
        size_t p = i + 2u;
        uint32_t sum_s = 0, sum_l = 0;
        uint32_t cnt_s = 0, cnt_l = 0;
        while (p < count) {
            if ((uint32_t)d[p] >= 10u * te) {
                break; /* next frame's header or an idle gap */
            }
            if (sg_anz_level(fl, p) != 0u || p + 1u >= count ||
                sg_anz_level(fl, p + 1u) != 1u) {
                ok = (nbits >= 12u); /* partial trailing junk ends the frame */
                break;
            }
            uint32_t lo = d[p];
            uint32_t hi = d[p + 1u];
            bool lo_s = sg_anz_in_10ths(lo, te, 6u, 14u);
            bool lo_l = sg_anz_in_10ths(lo, te, 15u, 27u);
            bool hi_s = sg_anz_in_10ths(hi, te, 6u, 14u);
            bool hi_l = sg_anz_in_10ths(hi, te, 15u, 27u);
            uint8_t bit;
            if (lo_l && hi_s) {
                bit = 1u;
                sum_l += lo;
                cnt_l++;
                sum_s += hi;
                cnt_s++;
            } else if (lo_s && hi_l) {
                bit = 0u;
                sum_s += lo;
                cnt_s++;
                sum_l += hi;
                cnt_l++;
            } else {
                ok = (nbits >= 12u); /* junk after a complete-looking frame */
                break;
            }
            if (nbits < 32u) {
                key = (key << 1) | bit;
                nbits++;
            }
            p += 2u;
            if (nbits >= 32u) {
                break;
            }
        }
        if (!ok || nbits < 12u) {
            i++;
            continue;
        }
        /* Every static 2T protocol here is strictly 1T/2T (CAME 320/640,
         * Nice FLO 700/1400, GateTX 350/700). An intermediate TE candidate
         * can make a 1:2.75 code (e.g. Doitrand 400/1100) fit the wide
         * short/long bands; the measured long:short ratio must stay ~2. */
        if (cnt_s < 4u || cnt_l < 4u) {
            i++;
            continue;
        }
        {
            const uint32_t avg_s = sum_s / cnt_s;
            const uint32_t avg_l = sum_l / cnt_l;
            if (avg_l * 10u < avg_s * 16u || avg_l * 10u > avg_s * 25u) {
                i++;
                continue;
            }
        }

        /* TE range + start-bit width + bit count identify the protocol; the
         * header LOW is only validated as "long" (>= 28*TE above) because the
         * leading idle gap merges into the first frame's header. */
        bool start2 = sg_anz_in_10ths(start, te, 15u, 26u);
        uint32_t hr = (hdr + te / 2u) / te;
        const char* pname = NULL;
        if (te <= 500u) {
            if (start2) {
                if (nbits == 24u) {
                    pname = "GateTX";
                }
            } else {
                if (nbits == 12u || nbits == 24u) {
                    pname = "CAME";
                }
            }
        } else {
            if (!start2 && nbits >= 12u && nbits <= 24u) {
                pname = "Nice FLO";
            }
        }
        if (pname == NULL) {
            i++;
            continue;
        }

        if (!have) {
            have = true;
            key0 = key;
            bits0 = nbits;
            proto0 = pname;
            rep = 1u;
            hdr_r0 = (hr > 255u) ? 255u : (uint8_t)hr;
        } else if (proto0 == pname && key0 == key && bits0 == nbits) {
            if (rep < 255u) {
                rep++;
            }
        }
        i = (p > i) ? p : i + 1u;
    }
    if (!have || proto0 == NULL) {
        return false;
    }
    out->valid = true;
    out->key_wide = false;
    strncpy(out->protocol, proto0, sizeof(out->protocol) - 1u);
    out->protocol[sizeof(out->protocol) - 1u] = '\0';
    out->key = key0;
    out->key64 = key0;
    out->bit_count = bits0;
    out->te_us = (uint16_t)te;
    out->repeats = rep;
    out->sync_ratio = hdr_r0;
    out->inverted = false;
    return true;
}

/* ------------------------------------------------------------------ */
/* Analyzer: Linear (10 bits, HIGH first, 3T/PWM, 42..44*TE frame gap)  */
/* ------------------------------------------------------------------ */

static bool sg_anz_try_linear(const uint16_t* d, size_t count, uint8_t fl, uint32_t te,
                              triada_subghz_analysis_t* out) {
    if (te < 330u || te > 750u) {
        return false;
    }
    bool have = false;
    uint32_t key0 = 0;
    uint8_t rep = 0;
    uint8_t gap_r0 = 0;

    for (size_t g = 0; g < count; g++) {
        if (sg_anz_level(fl, g) != 0u) {
            continue;
        }
        uint32_t gap = d[g];
        if (!sg_anz_in_10ths(gap, te, 280u, 660u) || g < 19u) {
            continue;
        }
        size_t st = g - 19u; /* HIGH of bit 9 */
        if (sg_anz_level(fl, st) != 1u) {
            continue;
        }

        /* Frame-local pulse-width estimation: shorts cluster around TE,
         * longs around 3*TE. Taking the median of the short cluster keeps
         * decoding stable when the global TE candidate is slightly off. */
        uint16_t w[19];
        for (int k = 0; k < 10; k++) {
            w[k * 2] = d[st + (size_t)k * 2u];
            if (k < 9) {
                w[k * 2 + 1] = d[st + (size_t)k * 2u + 1u];
            }
        }
        /* w[] laid out as [high_k, low_k] pairs for k=0..8 then high_9 at 18 */
        uint16_t sorted[19];
        memcpy(sorted, w, sizeof(sorted));
        for (size_t i = 1; i < 19u; i++) {
            uint16_t v = sorted[i];
            size_t j = i;
            while (j > 0u && sorted[j - 1u] > v) {
                sorted[j] = sorted[j - 1u];
                j--;
            }
            sorted[j] = v;
        }
        if (sorted[0] == 0u) {
            continue;
        }
        uint32_t two_min = (uint32_t)sorted[0] * 2u;
        size_t nsh = 0;
        while (nsh < 19u && (uint32_t)sorted[nsh] <= two_min) {
            nsh++;
        }
        if (nsh < 6u) {
            continue;
        }
        /* Mean of the short cluster: unbiased under alternating jitter, where
         * the median of short pulses can stick to one jitter side. */
        uint32_t sum = 0;
        for (size_t i = 0; i < nsh; i++) {
            sum += sorted[i];
        }
        uint32_t s = (sum + (uint32_t)nsh / 2u) / (uint32_t)nsh;
        if (s == 0u) {
            continue;
        }

        uint32_t key = 0;
        bool ok = true;
        uint32_t bit0 = 0;
        for (int k = 0; k < 10; k++) {
            uint32_t vh = w[k * 2];
            bool hs = sg_anz_in_10ths(vh, s, 6u, 14u);
            bool hl = sg_anz_in_10ths(vh, s, 24u, 36u);
            uint32_t bit;
            if (hl) {
                bit = 1u;
            } else if (hs) {
                bit = 0u;
            } else {
                ok = false;
                break;
            }
            if (k < 9) {
                uint32_t vl = w[k * 2 + 1];
                bool ls = sg_anz_in_10ths(vl, s, 6u, 14u);
                bool ll = sg_anz_in_10ths(vl, s, 24u, 36u);
                if (bit != 0u ? !ls : !ll) {
                    ok = false;
                    break;
                }
            }
            key = (key << 1) | bit;
            if (k == 9) {
                bit0 = bit;
            }
        }
        if (!ok) {
            continue;
        }
        /* Frame gap vs the local short pulse: 42*TE when bit 0 is 1, 44*TE
         * when it is 0 (+-14%). This keeps Princeton's ~30*TE guard
         * (preceded by a 1*TE pilot) out of the Linear match. */
        uint32_t ratio10 = (gap * 10u + s / 2u) / s;
        uint32_t g10 = (bit0 != 0u) ? 420u : 440u;
        uint32_t lo = g10 * 86u / 100u;
        uint32_t hi = g10 * 114u / 100u;
        if (ratio10 < lo || ratio10 > hi) {
            continue;
        }
        uint8_t gr = (uint8_t)((ratio10 + 5u) / 10u); /* whole-TE ratio (42/44) */
        if (!have) {
            have = true;
            key0 = key;
            rep = 1u;
            gap_r0 = gr;
            te = s;
        } else if (key0 == key) {
            if (rep < 255u) {
                rep++;
            }
        }
    }
    if (!have) {
        return false;
    }
    out->valid = true;
    out->key_wide = false;
    strcpy(out->protocol, "Linear");
    out->key = key0;
    out->key64 = key0;
    out->bit_count = 10u;
    out->te_us = (uint16_t)te;
    out->repeats = rep;
    out->sync_ratio = gap_r0;
    out->inverted = false;
    return true;
}

/* ------------------------------------------------------------------ */
/* Analyzer entry: candidate TE search for the static protocol family   */
/* ------------------------------------------------------------------ */

bool sg_proto_analyze(const uint16_t* d, size_t count, uint8_t fl, triada_subghz_analysis_t* out) {
    if (d == NULL || count < 20u || out == NULL) {
        return false;
    }
    uint32_t uniq[SG_ANZ_TE_MAX_OUT];
    const size_t nu = sg_anz_te_candidates(d, count, fl, uniq, SG_ANZ_TE_MAX_OUT);
    for (size_t k = 0; k < nu; k++) {
        if (sg_anz_try_2t(d, count, fl, uniq[k], out)) {
            return true;
        }
        if (sg_anz_try_linear(d, count, fl, uniq[k], out)) {
            return true;
        }
    }
    return false;
}
