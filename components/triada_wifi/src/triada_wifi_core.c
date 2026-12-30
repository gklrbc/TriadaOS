/* TriadaOS - triada_wifi core: pure C11 logic (host-testable).
 *
 * Contains everything that does not touch the ESP-IDF WiFi driver:
 * wifi.txt credential parsing, 802.11 deauthentication frame construction
 * and raw frame classification/address extraction used by the promiscuous
 * client sniffer. Compile with stdint/stdbool/stddef/string/ctype only. */

#include "triada_wifi.h"

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* MAC helpers                                                         */
/* ------------------------------------------------------------------ */

const uint8_t triada_wifi_mac_broadcast[TRIADA_WIFI_MAC_LEN] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

bool triada_wifi_mac_is_client(const uint8_t mac[TRIADA_WIFI_MAC_LEN]) {
    if (!mac) {
        return false;
    }
    if (mac[0] & 0x01) {
        return false; /* broadcast/multicast (group bit set) */
    }
    for (size_t i = 0; i < TRIADA_WIFI_MAC_LEN; i++) {
        if (mac[i] != 0x00) {
            return true;
        }
    }
    return false; /* all-zero */
}

bool triada_wifi_mac_equal(const uint8_t a[TRIADA_WIFI_MAC_LEN], const uint8_t b[TRIADA_WIFI_MAC_LEN]) {
    if (!a || !b) {
        return false;
    }
    return memcmp(a, b, TRIADA_WIFI_MAC_LEN) == 0;
}

/* ------------------------------------------------------------------ */
/* wifi.txt credentials parser                                         */
/* ------------------------------------------------------------------ */

/* Trim whitespace within [lo, hi) and return the trimmed span. */
static void trim_within(const char* s, size_t lo, size_t hi, size_t* begin, size_t* end) {
    size_t b = lo;
    size_t e = hi;
    while (b < e && isspace((unsigned char)s[b])) {
        b++;
    }
    while (e > b && isspace((unsigned char)s[e - 1])) {
        e--;
    }
    *begin = b;
    *end = e;
}

/* Case-insensitive key comparison over the span [begin, end). */
static bool span_key_is(const char* s, size_t begin, size_t end, const char* name) {
    size_t i = 0;
    while (begin + i < end && name[i] != '\0') {
        if (tolower((unsigned char)s[begin + i]) != (unsigned char)name[i]) {
            return false;
        }
        i++;
    }
    return (begin + i == end) && (name[i] == '\0');
}

/* Strip one matching pair of surrounding quotes from the span, if present. */
static void span_unquote(const char* s, size_t* begin, size_t* end) {
    if (*end - *begin < 2) {
        return;
    }
    const char first = s[*begin];
    if ((first == '"' && s[*end - 1] == '"') || (first == '\'' && s[*end - 1] == '\'')) {
        (*begin)++;
        (*end)--;
    }
}

/* Copy the span into out with NUL termination, truncating when needed. */
static void span_copy(const char* s, size_t begin, size_t end, char* out, size_t cap) {
    size_t len = end - begin;
    if (len >= cap) {
        len = cap - 1;
    }
    memcpy(out, s + begin, len);
    out[len] = '\0';
}

static void parse_creds_line(const char* s,
                             size_t len,
                             char* ssid,
                             size_t ssid_cap,
                             char* pass,
                             size_t pass_cap,
                             bool* found_ssid) {
    size_t line_b, line_e;
    trim_within(s, 0, len, &line_b, &line_e);
    if (line_b >= line_e) {
        return; /* blank line */
    }
    if (s[line_b] == '#') {
        return; /* comment line */
    }

    size_t eq = line_b;
    while (eq < line_e && s[eq] != '=') {
        eq++;
    }
    if (eq >= line_e) {
        return; /* not a key=value line */
    }

    size_t key_b, key_e;
    trim_within(s, line_b, eq, &key_b, &key_e);
    size_t val_b, val_e;
    trim_within(s, eq + 1, line_e, &val_b, &val_e);

    if (span_key_is(s, key_b, key_e, "ssid")) {
        span_unquote(s, &val_b, &val_e);
        span_copy(s, val_b, val_e, ssid, ssid_cap);
        *found_ssid = true;
    } else if (span_key_is(s, key_b, key_e, "password")) {
        span_unquote(s, &val_b, &val_e);
        span_copy(s, val_b, val_e, pass, pass_cap);
    }
}

bool triada_wifi_parse_creds(const char* text, char* ssid, size_t ssid_cap, char* pass, size_t pass_cap) {
    if (!text || !ssid || !pass || ssid_cap == 0 || pass_cap == 0) {
        return false;
    }
    ssid[0] = '\0';
    pass[0] = '\0';

    bool found_ssid = false;
    const char* p = text;
    /* Tolerate a UTF-8 BOM (Windows Notepad writes one by default); without
     * this the first key reads "\xEF\xBB\xBFssid" and never matches. */
    if ((unsigned char)p[0] == 0xEFu && (unsigned char)p[1] == 0xBBu &&
        (unsigned char)p[2] == 0xBFu) {
        p += 3;
    }
    while (*p != '\0') {
        const char* eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        parse_creds_line(p, len, ssid, ssid_cap, pass, pass_cap, &found_ssid);
        if (!eol) {
            break;
        }
        p = eol + 1;
    }
    return found_ssid && ssid[0] != '\0';
}

/* ------------------------------------------------------------------ */
/* 802.11 deauthentication frame builder                               */
/* ------------------------------------------------------------------ */

size_t triada_wifi_build_deauth_frame(uint8_t out_frame[TRIADA_WIFI_DEAUTH_FRAME_LEN],
                                      const uint8_t dest[TRIADA_WIFI_MAC_LEN],
                                      const uint8_t bssid[TRIADA_WIFI_MAC_LEN],
                                      uint8_t reason) {
    if (!out_frame || !dest || !bssid) {
        return 0;
    }
    out_frame[0] = 0xC0; /* frame control: mgmt (00), subtype 0b1100 = deauth */
    out_frame[1] = 0x00; /* flags */
    out_frame[2] = 0x00; /* duration: 0 */
    out_frame[3] = 0x00;
    memcpy(&out_frame[4], dest, TRIADA_WIFI_MAC_LEN);  /* addr1: RA = target client (or broadcast) */
    memcpy(&out_frame[10], bssid, TRIADA_WIFI_MAC_LEN); /* addr2: TA = spoofed AP (BSSID) */
    memcpy(&out_frame[16], bssid, TRIADA_WIFI_MAC_LEN); /* addr3: BSSID */
    out_frame[22] = 0x00; /* sequence control: 0 (driver fills it with en_sys_seq=true) */
    out_frame[23] = 0x00;
    out_frame[24] = reason; /* reason code */
    out_frame[25] = 0x00;   /* reason code high byte / reserved */
    return TRIADA_WIFI_DEAUTH_FRAME_LEN;
}

/* ------------------------------------------------------------------ */
/* 802.11 frame classification                                         */
/* ------------------------------------------------------------------ */

bool triada_wifi_parse_frame(const uint8_t* frame, size_t len, triada_wifi_frame_info_t* out) {
    if (!frame || !out || len < 24) {
        return false;
    }
    const uint16_t fc = (uint16_t)frame[0] | ((uint16_t)frame[1] << 8);
    if ((fc & 0x0003u) != 0u) {
        return false; /* protocol version must be 0 */
    }

    memset(out, 0, sizeof(*out));
    out->type = (uint8_t)((fc >> 2) & 0x3u);
    out->subtype = (uint8_t)((fc >> 4) & 0xFu);
    out->to_ds = (uint8_t)((fc >> 8) & 0x1u);
    out->from_ds = (uint8_t)((fc >> 9) & 0x1u);
    out->more_frag = ((fc & 0x0400u) != 0u);
    out->retry = ((fc & 0x0800u) != 0u);
    out->protected_frame = ((fc & 0x4000u) != 0u);
    out->order = ((fc & 0x8000u) != 0u);

    memcpy(out->addr1, &frame[4], TRIADA_WIFI_MAC_LEN);

    if (out->type == TRIADA_WIFI_FRAME_TYPE_CTRL) {
        /* Control frames carry only a RA (addr1); TA (addr2) exists in
         * RTS(11), PS-Poll(10), BlockAckReq(8) and BlockAck(9) frames. */
        if (out->subtype >= 8 && out->subtype <= 11) {
            memcpy(out->addr2, &frame[10], TRIADA_WIFI_MAC_LEN);
        }
        return true; /* header_len stays 0: subtype-specific layout */
    }

    memcpy(out->addr2, &frame[10], TRIADA_WIFI_MAC_LEN);
    memcpy(out->addr3, &frame[16], TRIADA_WIFI_MAC_LEN);

    if (out->type == TRIADA_WIFI_FRAME_TYPE_MGMT) {
        out->header_len = 24;
        return true;
    }

    /* Data frame: optional addr4 (ToDS && FromDS), QoS control (subtype
     * bit 0x08) and HT control (Order bit with QoS). */
    out->has_addr4 = (out->to_ds != 0u) && (out->from_ds != 0u);
    size_t header_len = 24;
    if (out->has_addr4) {
        if (len < 30) {
            return false;
        }
        memcpy(out->addr4, &frame[24], TRIADA_WIFI_MAC_LEN);
        header_len += 6;
    }
    out->qos = ((out->subtype & 0x08u) != 0u);
    if (out->qos) {
        header_len += 2;
    }
    if (out->qos && out->order) {
        header_len += 4; /* +HT control field */
    }
    out->header_len = header_len;
    return true;
}

bool triada_wifi_frame_station(const triada_wifi_frame_info_t* info,
                               uint8_t out_sta[TRIADA_WIFI_MAC_LEN],
                               uint8_t out_bssid[TRIADA_WIFI_MAC_LEN]) {
    if (!info || !out_sta || !out_bssid) {
        return false;
    }
    if (info->type != TRIADA_WIFI_FRAME_TYPE_DATA) {
        return false; /* client discovery only looks at data frames */
    }

    const uint8_t* sta = NULL;
    const uint8_t* bss = NULL;
    if (info->to_ds != 0u && info->from_ds == 0u) {
        bss = info->addr1; /* client -> AP: RA is the AP */
        sta = info->addr2; /* TA is the client */
    } else if (info->to_ds == 0u && info->from_ds != 0u) {
        bss = info->addr2; /* AP -> client: TA is the AP */
        sta = info->addr1; /* RA is the client */
    } else {
        return false; /* ad-hoc (neither) or WDS (both): no AP association */
    }

    if (!triada_wifi_mac_is_client(sta)) {
        return false;
    }
    if (triada_wifi_mac_equal(sta, bss)) {
        return false; /* STA address equals the AP itself */
    }

    memcpy(out_sta, sta, TRIADA_WIFI_MAC_LEN);
    memcpy(out_bssid, bss, TRIADA_WIFI_MAC_LEN);
    return true;
}

/* ------------------------------------------------------------------ */
/* Time-sync wire helpers (NTPv4 client packet + HTTP Date header)      */
/* ------------------------------------------------------------------ */

static uint32_t ts_be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

void triada_wifi_ntp_build_request(uint8_t pkt[48]) {
    if (!pkt) {
        return;
    }
    memset(pkt, 0, 48);
    /* LI = 0, VN = 4, Mode = 3 (client) - same first byte as Arduino's
     * NTPClient used by Bruce. */
    pkt[0] = 0x23;
}

bool triada_wifi_ntp_parse_reply(const uint8_t pkt[48], size_t len, int64_t* out_epoch, uint32_t* out_us) {
    if (pkt == NULL || len < 48 || out_epoch == NULL) {
        return false;
    }
    const uint8_t mode = (uint8_t)(pkt[0] & 0x07u);
    if (mode != 4u) {
        return false; /* not a server reply */
    }
    if (pkt[1] == 0u || pkt[1] > 15u) {
        return false; /* kiss-o'-death / unsynchronised server */
    }
    const uint32_t secs = ts_be32(&pkt[40]); /* transmit timestamp, NTP era 0 */
    const uint32_t frac = ts_be32(&pkt[44]);
    /* Reject anything before 2020-01-01 (unset / bogus clock). */
    if (secs <= (uint32_t)(2208988800UL + 1577836800UL)) {
        return false;
    }
    *out_epoch = (int64_t)(secs - 2208988800UL);
    if (out_us != NULL) {
        *out_us = (uint32_t)(((uint64_t)frac * 1000000ULL) >> 32);
    }
    return true;
}

/* Days since 1970-01-01 for a proleptic Gregorian civil date (Hinnant). */
static int64_t civil_days(int y, unsigned m, unsigned d) {
    y -= (m <= 2u) ? 1 : 0;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153u * (m + (m > 2u ? (unsigned)-3 : 9u)) + 2u) / 5u + d - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097LL + (int64_t)doe - 719468LL;
}

static int month_from_name(const char* s) {
    static const char* const names[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    for (int i = 0; i < 12; i++) {
        if ((s[0] | 0x20) == (names[i][0] | 0x20) && (s[1] | 0x20) == (names[i][1] | 0x20) &&
            (s[2] | 0x20) == (names[i][2] | 0x20)) {
            return i + 1;
        }
    }
    return 0;
}

bool triada_wifi_http_date_parse(const char* value, int64_t* out_epoch) {
    if (value == NULL || out_epoch == NULL) {
        return false;
    }
    const char* p = value;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    /* Optional "Date:" field name. */
    if ((p[0] | 0x20) == 'd' && (p[1] | 0x20) == 'a' && (p[2] | 0x20) == 't' && (p[3] | 0x20) == 'e' &&
        p[4] == ':') {
        p += 5;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
    }
    /* Optional day-of-week, comma separated ("Tue, "). */
    const char* q = p;
    while ((*q >= 'A' && *q <= 'Z') || (*q >= 'a' && *q <= 'z')) {
        q++;
    }
    if (*q == ',') {
        p = q + 1;
        while (*p == ' ') {
            p++;
        }
    }
    /* day */
    unsigned day = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9' && digits < 2) {
        day = day * 10u + (unsigned)(*p - '0');
        p++;
        digits++;
    }
    if (digits == 0 || *p != ' ') {
        return false;
    }
    while (*p == ' ') {
        p++;
    }
    const int month = month_from_name(p);
    if (month == 0) {
        return false;
    }
    p += 3;
    if (*p != ' ') {
        return false;
    }
    while (*p == ' ') {
        p++;
    }
    int year = 0;
    digits = 0;
    while (*p >= '0' && *p <= '9' && digits < 4) {
        year = year * 10 + (int)(*p - '0');
        p++;
        digits++;
    }
    if (digits != 4 || *p != ' ') {
        return false;
    }
    while (*p == ' ') {
        p++;
    }
    unsigned hh = 0, mm = 0, ss = 0;
    if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9' || p[2] != ':' || p[3] < '0' || p[3] > '9' ||
        p[4] < '0' || p[4] > '9' || p[5] != ':' || p[6] < '0' || p[6] > '9' || p[7] < '0' || p[7] > '9') {
        return false;
    }
    hh = (unsigned)((p[0] - '0') * 10 + (p[1] - '0'));
    mm = (unsigned)((p[3] - '0') * 10 + (p[4] - '0'));
    ss = (unsigned)((p[6] - '0') * 10 + (p[7] - '0'));
    p += 8;
    /* RFC 1123 requires " GMT" (case-insensitive); tolerate trailing text. */
    if (*p == ' ') {
        p++;
        if ((p[0] | 0x20) != 'g' || (p[1] | 0x20) != 'm' || (p[2] | 0x20) != 't') {
            return false;
        }
    }
    if (day < 1u || day > 31u || hh > 23u || mm > 59u || ss > 60u || year < 2020 || year > 2199) {
        return false;
    }
    if (ss == 60u) {
        ss = 59u; /* leap second: clamp */
    }
    const int64_t days = civil_days(year, (unsigned)month, day);
    *out_epoch = days * 86400LL + (int64_t)hh * 3600LL + (int64_t)mm * 60LL + (int64_t)ss;
    return true;
}

/* ------------------------------------------------------------------ */
/* Local setup hotspot helpers (phone time page + DNS catch-all)       */
/* ------------------------------------------------------------------ */

bool triada_wifi_http_query_time(const char* target, int64_t* out_epoch) {
    if (!target || !out_epoch) {
        return false;
    }
    const char* q = strchr(target, '?');
    if (!q) {
        return false;
    }
    q++;
    while (*q != '\0') {
        const char* amp = strchr(q, '&');
        const size_t plen = amp ? (size_t)(amp - q) : strlen(q);
        if (plen > 2 && strncmp(q, "t=", 2) == 0) {
            if (plen - 2 > 18) {
                return false;
            }
            int64_t v = 0;
            for (size_t i = 2; i < plen; ++i) {
                const char ch = q[i];
                if (ch < '0' || ch > '9') {
                    return false;
                }
                v = v * 10 + (ch - '0');
                if (v > 4102444800000LL) {
                    return false; /* beyond year 2100 even in milliseconds */
                }
            }
            if (v >= 1000000000000LL) {
                v /= 1000; /* phone sent milliseconds */
            }
            if (v < 1577836800LL || v > 4102444800LL) {
                return false; /* outside 2020..2100 */
            }
            *out_epoch = v;
            return true;
        }
        if (!amp) {
            break;
        }
        q = amp + 1;
    }
    return false;
}

size_t triada_wifi_dns_reply(const uint8_t* query,
                             size_t len,
                             const uint8_t ip4[4],
                             uint8_t* out,
                             size_t cap) {
    if (!query || !ip4 || !out || len < 12 || cap < 12) {
        return 0;
    }
    const uint16_t flags = (uint16_t)(((uint16_t)query[2] << 8) | query[3]);
    if ((flags & 0x8000u) != 0u) {
        return 0; /* already a response */
    }
    if ((flags & 0x7800u) != 0u) {
        return 0; /* opcode other than standard QUERY */
    }
    size_t pos = 12;
    while (pos < len) {
        const uint8_t l = query[pos];
        if (l == 0) {
            pos++;
            break;
        }
        if ((l & 0xC0u) != 0u) {
            return 0; /* compression pointer inside QNAME */
        }
        if (pos + 1u + (size_t)l > len) {
            return 0;
        }
        pos += 1u + (size_t)l;
    }
    if (pos + 4u > len) {
        return 0; /* missing QTYPE / QCLASS */
    }
    const uint16_t qtype = (uint16_t)(((uint16_t)query[pos] << 8) | query[pos + 1u]);
    const size_t qend = pos + 4u;
    const size_t qlen = qend - 12u;
    const bool want_a = (qtype == 1u);
    const size_t need = 12u + qlen + (want_a ? 16u : 0u);
    if (need > cap) {
        return 0;
    }
    memcpy(out, query, 12u);
    out[2] = 0x81u; /* QR=1, RD copied */
    out[3] = 0x80u; /* RA=1, RCODE=NOERROR */
    out[4] = 0x00u;
    out[5] = 0x01u; /* QDCOUNT: exactly the one question copied below */
    out[6] = 0x00u;
    out[7] = want_a ? 0x01u : 0x00u; /* ANCOUNT */
    out[8] = 0x00u;
    out[9] = 0x00u; /* NSCOUNT */
    out[10] = 0x00u;
    out[11] = 0x00u; /* ARCOUNT */
    memcpy(out + 12u, query + 12u, qlen);
    if (want_a) {
        uint8_t* a = out + 12u + qlen;
        a[0] = 0xC0u;
        a[1] = 0x0Cu; /* name pointer to offset 12 */
        a[2] = 0x00u;
        a[3] = 0x01u; /* TYPE A */
        a[4] = 0x00u;
        a[5] = 0x01u; /* CLASS IN */
        a[6] = 0x00u;
        a[7] = 0x00u;
        a[8] = 0x00u;
        a[9] = 60u; /* TTL 60 s */
        a[10] = 0x00u;
        a[11] = 0x04u; /* RDLENGTH 4 */
        memcpy(a + 12u, ip4, 4u);
    }
    return need;
}
