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
