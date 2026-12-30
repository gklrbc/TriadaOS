/* TriadaOS - host tests for the triada_wifi pure core (MSVC, C11).
 *
 * Covers the wifi.txt credentials parser, the 802.11 deauthentication frame
 * builder and the raw frame classifier/address extraction used by the
 * promiscuous client sniffer. Build and run with run_tests.bat (cl.exe). */

#include <stdio.h>
#include <string.h>

#include "../../components/triada_wifi/include/triada_wifi.h"

static int g_checks;
static int g_failed;

#define CHECK(cond)                                                                              \
    do {                                                                                         \
        if (!(cond)) {                                                                           \
            printf("FAIL %s(%d): %s\n", __FILE__, __LINE__, #cond);                              \
            g_failed++;                                                                          \
        } else {                                                                                 \
            g_checks++;                                                                          \
        }                                                                                        \
    } while (0)

#define CHECK_MEM(got, expect, len)                                                              \
    do {                                                                                         \
        const unsigned char* g_ = (const unsigned char*)(got);                                   \
        const unsigned char* e_ = (const unsigned char*)(expect);                                \
        size_t n_ = (len);                                                                       \
        if (memcmp(g_, e_, n_) != 0) {                                                           \
            size_t i_;                                                                           \
            for (i_ = 0; i_ < n_ && g_[i_] == e_[i_]; i_++) {                                     \
            }                                                                                    \
            printf("FAIL %s(%d): mem mismatch at %zu of %zu\n", __FILE__, __LINE__, i_, n_);     \
            g_failed++;                                                                          \
        } else {                                                                                 \
            g_checks++;                                                                          \
        }                                                                                        \
    } while (0)

/* ------------------------------------------------------------------ */
/* Credentials parser                                                  */
/* ------------------------------------------------------------------ */

static void test_creds_normal(void) {
    static const char text[] = "ssid=HomeNet\npassword=secret123\n";
    char ssid[33];
    char pass[65];
    CHECK(triada_wifi_parse_creds(text, ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(strcmp(ssid, "HomeNet") == 0);
    CHECK(strcmp(pass, "secret123") == 0);
}

static void test_creds_quotes(void) {
    static const char text[] = "  ssid  =  \"My Home Net\"  \npassword='p@ss w0rd'\n";
    char ssid[33];
    char pass[65];
    CHECK(triada_wifi_parse_creds(text, ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(strcmp(ssid, "My Home Net") == 0);
    CHECK(strcmp(pass, "p@ss w0rd") == 0);
}

static void test_creds_comments_crlf(void) {
    static const char text[] =
        "# TriadaOS wifi config\r\n"
        "\r\n"
        "this line has no = sign\r\n"
        "ssid=Cafe Guest\r\n"
        "#password=wrong\r\n"
        "password=realpw\r\n";
    char ssid[33];
    char pass[65];
    CHECK(triada_wifi_parse_creds(text, ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(strcmp(ssid, "Cafe Guest") == 0);
    CHECK(strcmp(pass, "realpw") == 0);
}

static void test_creds_missing_password(void) {
    static const char text[] = "ssid=OpenNet\n";
    char ssid[33];
    char pass[65];
    CHECK(triada_wifi_parse_creds(text, ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(strcmp(ssid, "OpenNet") == 0);
    CHECK(pass[0] == '\0');
}

static void test_creds_password_first(void) {
    static const char text[] = "password=xyz\nssid=Last\n";
    char ssid[33];
    char pass[65];
    CHECK(triada_wifi_parse_creds(text, ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(strcmp(ssid, "Last") == 0);
    CHECK(strcmp(pass, "xyz") == 0);
}

static void test_creds_utf8(void) {
    /* "Р¤РѕСЂРјР°" / "РїР°СЂРѕР»СЊ" as raw UTF-8 bytes. */
    static const char text[] = "ssid=\xD0\xA4\xD0\xBE\xD1\x80\xD0\xBC\xD0\xB0\n"
                               "password=\xD0\xBF\xD0\xB0\xD1\x80\xD0\xBE\xD0\xBB\xD1\x8C\n";
    static const char ssid_expect[] = "\xD0\xA4\xD0\xBE\xD1\x80\xD0\xBC\xD0\xB0";
    static const char pass_expect[] = "\xD0\xBF\xD0\xB0\xD1\x80\xD0\xBE\xD0\xBB\xD1\x8C";
    char ssid[33];
    char pass[65];
    CHECK(triada_wifi_parse_creds(text, ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(strlen(ssid) == strlen(ssid_expect));
    CHECK_MEM(ssid, ssid_expect, strlen(ssid_expect));
    CHECK(strlen(pass) == strlen(pass_expect));
    CHECK_MEM(pass, pass_expect, strlen(pass_expect));
}

static void test_creds_truncation(void) {
    char text[64];
    char ssid[33];
    char pass[4];
    memcpy(text, "ssid=", 5);
    memset(text + 5, 'A', 40); /* 40-byte SSID exceeds the 32-octet limit */
    text[45] = '\n';
    text[46] = '\0';
    CHECK(triada_wifi_parse_creds(text, ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(strlen(ssid) == 32); /* truncated to the 802.11 maximum */
    CHECK(ssid[31] == 'A');
    CHECK(pass[0] == '\0');
}

static void test_creds_hash_in_value(void) {
    static const char text[] = "ssid=Net\npassword=ab#cd\n";
    char ssid[33];
    char pass[65];
    CHECK(triada_wifi_parse_creds(text, ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(strcmp(ssid, "Net") == 0);
    CHECK(strcmp(pass, "ab#cd") == 0); /* '#' inside a value is kept */
}

static void test_creds_utf8_bom(void) {
    /* Windows Notepad "UTF-8 with BOM" writes a BOM before the first key. */
    static const char text[] = "\xEF\xBB\xBFssid=BomNet\r\npassword=bompass\r\n";
    char ssid[33];
    char pass[65];
    CHECK(triada_wifi_parse_creds(text, ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(strcmp(ssid, "BomNet") == 0);
    CHECK(strcmp(pass, "bompass") == 0);
}

static void test_creds_invalid(void) {
    char ssid[33];
    char pass[65];
    CHECK(!triada_wifi_parse_creds(NULL, ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(!triada_wifi_parse_creds("", ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(!triada_wifi_parse_creds("password=x\n", ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(!triada_wifi_parse_creds("ssid=\npassword=x\n", ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(triada_wifi_parse_creds("ssid=Net\n", ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(strcmp(ssid, "Net") == 0);
    CHECK(pass[0] == '\0');
    CHECK(!triada_wifi_parse_creds("ssid=Net\npassword=x\n", ssid, 0, pass, sizeof(pass)));
    CHECK(!triada_wifi_parse_creds("ssid=Net\npassword=x\n", ssid, sizeof(ssid), NULL, 10));
}

static void test_creds_case_and_last_wins(void) {
    static const char upper[] = "SSID=UpperNet\nPASSWORD=pw\n";
    static const char twice[] = "ssid=First\nssid=Second\npassword=p\n";
    char ssid[33];
    char pass[65];
    CHECK(triada_wifi_parse_creds(upper, ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(strcmp(ssid, "UpperNet") == 0);
    CHECK(strcmp(pass, "pw") == 0);
    CHECK(triada_wifi_parse_creds(twice, ssid, sizeof(ssid), pass, sizeof(pass)));
    CHECK(strcmp(ssid, "Second") == 0); /* later assignment wins */
    CHECK(strcmp(pass, "p") == 0);
}

/* ------------------------------------------------------------------ */
/* Deauth frame builder                                                */
/* ------------------------------------------------------------------ */

static void test_deauth_frame_client(void) {
    static const uint8_t client[6] = {0xDE, 0xAD, 0xBE, 0xEF, 0x12, 0x34};
    static const uint8_t bssid[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    static const uint8_t expect[26] = {
        0xC0, 0x00, 0x00, 0x00,             /* fc deauth, duration 0 */
        0xDE, 0xAD, 0xBE, 0xEF, 0x12, 0x34, /* addr1 = client */
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, /* addr2 = bssid */
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, /* addr3 = bssid */
        0x00, 0x00,                         /* sequence control */
        0x07, 0x00,                         /* reason 7, reserved */
    };
    uint8_t frame[TRIADA_WIFI_DEAUTH_FRAME_LEN];
    CHECK(triada_wifi_build_deauth_frame(frame, client, bssid, TRIADA_WIFI_DEAUTH_REASON) == 26);
    CHECK_MEM(frame, expect, 26);
}

static void test_deauth_frame_broadcast(void) {
    static const uint8_t bssid[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    static const uint8_t expect[26] = {
        0xC0, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, /* addr1 = broadcast */
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
        0x00, 0x00,
        0x07, 0x00,
    };
    uint8_t frame[TRIADA_WIFI_DEAUTH_FRAME_LEN];
    CHECK(triada_wifi_build_deauth_frame(frame, triada_wifi_mac_broadcast, bssid,
                                         TRIADA_WIFI_DEAUTH_REASON) == 26);
    CHECK_MEM(frame, expect, 26);
}

static void test_deauth_frame_invalid(void) {
    static const uint8_t mac[6] = {1, 2, 3, 4, 5, 6};
    uint8_t frame[TRIADA_WIFI_DEAUTH_FRAME_LEN];
    CHECK(triada_wifi_build_deauth_frame(NULL, mac, mac, 7) == 0);
    CHECK(triada_wifi_build_deauth_frame(frame, NULL, mac, 7) == 0);
    CHECK(triada_wifi_build_deauth_frame(frame, mac, NULL, 7) == 0);
}

/* ------------------------------------------------------------------ */
/* Frame classification                                                */
/* ------------------------------------------------------------------ */

static const uint8_t MAC_CLIENT[6] = {0xDE, 0xAD, 0xBE, 0xEF, 0x12, 0x34};
static const uint8_t MAC_AP[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
static const uint8_t MAC_DA[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};

static void test_frame_beacon(void) {
    static const uint8_t beacon[] = {
        0x80, 0x00,                         /* fc: mgmt, subtype 8 (beacon) */
        0x00, 0x00,                         /* duration */
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, /* addr1 = DA (broadcast) */
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, /* addr2 = SA / BSSID */
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, /* addr3 = BSSID */
        0x10, 0x00,                         /* seq ctl */
        0x00, 0x00, 0x12, 0x34,             /* body (timestamp bytes) */
    };
    triada_wifi_frame_info_t info;
    CHECK(triada_wifi_parse_frame(beacon, sizeof(beacon), &info));
    CHECK(info.type == TRIADA_WIFI_FRAME_TYPE_MGMT);
    CHECK(info.subtype == 8);
    CHECK(info.header_len == 24);
    CHECK(triada_wifi_mac_equal(info.addr2, MAC_AP));
    CHECK(triada_wifi_mac_equal(info.addr3, MAC_AP));

    uint8_t sta[6];
    uint8_t bss[6];
    CHECK(!triada_wifi_frame_station(&info, sta, bss)); /* beacons carry no client */
}

static void test_frame_data_tods(void) {
    static const uint8_t tods[] = {
        0x08, 0x01,                         /* fc: data, ToDS */
        0x00, 0x00,
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, /* addr1 = BSSID */
        0xDE, 0xAD, 0xBE, 0xEF, 0x12, 0x34, /* addr2 = STA */
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, /* addr3 = DA */
        0x10, 0x00,
        0x08, 0x00, 0xAA, 0xBB,
    };
    triada_wifi_frame_info_t info;
    CHECK(triada_wifi_parse_frame(tods, sizeof(tods), &info));
    CHECK(info.type == TRIADA_WIFI_FRAME_TYPE_DATA);
    CHECK(info.subtype == 0);
    CHECK(info.to_ds == 1);
    CHECK(info.from_ds == 0);
    CHECK(!info.has_addr4);
    CHECK(!info.qos);
    CHECK(info.header_len == 24);

    uint8_t sta[6];
    uint8_t bss[6];
    CHECK(triada_wifi_frame_station(&info, sta, bss));
    CHECK(triada_wifi_mac_equal(sta, MAC_CLIENT));
    CHECK(triada_wifi_mac_equal(bss, MAC_AP));
}

static void test_frame_data_fromds(void) {
    static const uint8_t fromds[] = {
        0x08, 0x02,                         /* fc: data, FromDS */
        0x00, 0x00,
        0xDE, 0xAD, 0xBE, 0xEF, 0x12, 0x34, /* addr1 = RA (client) */
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, /* addr2 = TA (AP/BSSID) */
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, /* addr3 = SA */
        0x10, 0x00,
        0x08, 0x00, 0xAA, 0xBB,
    };
    triada_wifi_frame_info_t info;
    CHECK(triada_wifi_parse_frame(fromds, sizeof(fromds), &info));
    CHECK(info.type == TRIADA_WIFI_FRAME_TYPE_DATA);
    CHECK(info.to_ds == 0);
    CHECK(info.from_ds == 1);
    CHECK(info.header_len == 24);

    uint8_t sta[6];
    uint8_t bss[6];
    CHECK(triada_wifi_frame_station(&info, sta, bss));
    CHECK(triada_wifi_mac_equal(sta, MAC_CLIENT));
    CHECK(triada_wifi_mac_equal(bss, MAC_AP));
}

static void test_frame_qos_wds_protected(void) {
    static const uint8_t qos_tods[] = {
        0x88, 0x01,                         /* fc: QoS data, ToDS */
        0x00, 0x00,
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
        0xDE, 0xAD, 0xBE, 0xEF, 0x12, 0x34,
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF,
        0x10, 0x00,
        0x00, 0x00, /* QoS control */
        0x08, 0x00, 0xAA, 0xBB,
    };
    triada_wifi_frame_info_t info;
    CHECK(triada_wifi_parse_frame(qos_tods, sizeof(qos_tods), &info));
    CHECK(info.qos);
    CHECK(info.header_len == 26);

    static const uint8_t wds[] = {
        0x08, 0x03,                         /* fc: data, ToDS + FromDS (WDS) */
        0x00, 0x00,
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, /* addr1 */
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, /* addr2 */
        0xDE, 0xAD, 0xBE, 0xEF, 0x12, 0x34, /* addr3 */
        0x10, 0x00,
        0x99, 0x88, 0x77, 0x66, 0x55, 0x44, /* addr4 */
        0x08, 0x00, 0xAA, 0xBB,
    };
    CHECK(triada_wifi_parse_frame(wds, sizeof(wds), &info));
    CHECK(info.has_addr4);
    CHECK(info.header_len == 30);
    {
        static const uint8_t addr4_expect[6] = {0x99, 0x88, 0x77, 0x66, 0x55, 0x44};
        CHECK(triada_wifi_mac_equal(info.addr4, addr4_expect));
    }

    uint8_t sta[6];
    uint8_t bss[6];
    CHECK(!triada_wifi_frame_station(&info, sta, bss)); /* 4-address WDS is skipped */

    static const uint8_t prot_fromds[] = {
        0x08, 0x42, /* fc: data, FromDS, protected flag (bit 6) */
        0x00, 0x00,
        0xDE, 0xAD, 0xBE, 0xEF, 0x12, 0x34,
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF,
        0x10, 0x00,
        0x08, 0x00, 0xAA, 0xBB,
    };
    CHECK(triada_wifi_parse_frame(prot_fromds, sizeof(prot_fromds), &info));
    CHECK(info.protected_frame);
}

static void test_frame_ctrl(void) {
    static const uint8_t rts[] = {
        0xB4, 0x00,                         /* fc: ctrl, subtype 11 (RTS) */
        0x00, 0x00,
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, /* RA */
        0xDE, 0xAD, 0xBE, 0xEF, 0x12, 0x34, /* TA */
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* padding (real RTS is 16 bytes) */
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    triada_wifi_frame_info_t info;
    CHECK(triada_wifi_parse_frame(rts, sizeof(rts), &info));
    CHECK(info.type == TRIADA_WIFI_FRAME_TYPE_CTRL);
    CHECK(info.subtype == 11);
    CHECK(triada_wifi_mac_equal(info.addr1, MAC_DA));
    CHECK(triada_wifi_mac_equal(info.addr2, MAC_CLIENT));

    /* CTS/ACK-style frames are shorter than a MAC header and rejected. */
    static const uint8_t cts[] = {0xC4, 0x00, 0x00, 0x00, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
    CHECK(!triada_wifi_parse_frame(cts, sizeof(cts), &info));
}

static void test_frame_invalid(void) {
    static const uint8_t any[26] = {0};
    triada_wifi_frame_info_t info;
    CHECK(!triada_wifi_parse_frame(NULL, 26, &info));
    CHECK(!triada_wifi_parse_frame(any, 26, NULL));
    CHECK(!triada_wifi_parse_frame(any, 23, &info)); /* shorter than a MAC header */
    static const uint8_t bad_version[26] = {0x0D, 0x00}; /* protocol version 3 */
    CHECK(!triada_wifi_parse_frame(bad_version, sizeof(bad_version), &info));

    /* Builder output must round-trip through the classifier as a deauth. */
    uint8_t frame[TRIADA_WIFI_DEAUTH_FRAME_LEN];
    CHECK(triada_wifi_build_deauth_frame(frame, MAC_CLIENT, MAC_AP, TRIADA_WIFI_DEAUTH_REASON) == 26);
    CHECK(triada_wifi_parse_frame(frame, sizeof(frame), &info));
    CHECK(info.type == TRIADA_WIFI_FRAME_TYPE_MGMT);
    CHECK(info.subtype == 12); /* deauth */
    CHECK(triada_wifi_mac_equal(info.addr1, MAC_CLIENT));
    CHECK(triada_wifi_mac_equal(info.addr2, MAC_AP));
}

static void test_frame_station_rejects(void) {
    /* Multicast "client" and STA == BSSID must be rejected. */
    static const uint8_t mcast[] = {
        0x08, 0x01, 0x00, 0x00,
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
        0x01, 0x00, 0x5E, 0x00, 0x00, 0x01, /* multicast STA */
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF,
        0x10, 0x00, 0x08, 0x00,
    };
    static const uint8_t same[] = {
        0x08, 0x01, 0x00, 0x00,
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, /* STA == BSSID */
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF,
        0x10, 0x00, 0x08, 0x00,
    };
    triada_wifi_frame_info_t info;
    uint8_t sta[6];
    uint8_t bss[6];
    CHECK(triada_wifi_parse_frame(mcast, sizeof(mcast), &info));
    CHECK(!triada_wifi_frame_station(&info, sta, bss));
    CHECK(triada_wifi_parse_frame(same, sizeof(same), &info));
    CHECK(!triada_wifi_frame_station(&info, sta, bss));
}

/* ------------------------------------------------------------------ */
/* MAC helpers                                                         */
/* ------------------------------------------------------------------ */

static void test_mac_helpers(void) {
    static const uint8_t unicast[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    static const uint8_t mcast[6] = {0x01, 0x00, 0x5E, 0x00, 0x00, 0x01};
    static const uint8_t zero[6] = {0};
    CHECK(triada_wifi_mac_is_client(unicast));
    CHECK(!triada_wifi_mac_is_client(triada_wifi_mac_broadcast));
    CHECK(!triada_wifi_mac_is_client(mcast));
    CHECK(!triada_wifi_mac_is_client(zero));
    CHECK(!triada_wifi_mac_is_client(NULL));
    CHECK(triada_wifi_mac_equal(unicast, unicast));
    CHECK(!triada_wifi_mac_equal(unicast, mcast));
    CHECK(!triada_wifi_mac_equal(unicast, NULL));
}


/* ------------------------------------------------------------------ */
/* Time-sync wire helpers                                              */
/* ------------------------------------------------------------------ */

static void put_be32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void test_ntp_request(void) {
    uint8_t pkt[48];
    memset(pkt, 0xAA, sizeof(pkt));
    triada_wifi_ntp_build_request(pkt);
    CHECK(pkt[0] == 0x23); /* VN=4, mode=3 */
    for (size_t i = 1; i < sizeof(pkt); i++) {
        CHECK(pkt[i] == 0);
    }
}

static void test_ntp_reply(void) {
    uint8_t pkt[48];
    int64_t epoch = 0;
    uint32_t us = 0;
    memset(pkt, 0, sizeof(pkt));
    /* 2026-12-29 06:22:28 UTC = 1798438948; NTP secs = +2208988800 */
    const uint32_t unix_sec = 1798438948u;
    pkt[0] = 0x24; /* LI=0 VN=4 mode=4 */
    pkt[1] = 2;    /* stratum */
    put_be32(&pkt[40], unix_sec + 2208988800u);
    put_be32(&pkt[44], 0x80000000u); /* 0.5 s */
    CHECK(triada_wifi_ntp_parse_reply(pkt, sizeof(pkt), &epoch, &us));
    CHECK(epoch == (int64_t)unix_sec);
    CHECK(us == 500000u);

    /* truncated reply */
    CHECK(!triada_wifi_ntp_parse_reply(pkt, 47, &epoch, &us));
    /* wrong mode (client request echoed) */
    pkt[0] = 0x23;
    CHECK(!triada_wifi_ntp_parse_reply(pkt, sizeof(pkt), &epoch, &us));
    pkt[0] = 0x24;
    /* kiss-o'-death (stratum 0) */
    pkt[1] = 0;
    CHECK(!triada_wifi_ntp_parse_reply(pkt, sizeof(pkt), &epoch, &us));
    pkt[1] = 1;
    /* pre-2020 timestamp (year 2000) */
    put_be32(&pkt[40], 2208988800u + 946684800u);
    CHECK(!triada_wifi_ntp_parse_reply(pkt, sizeof(pkt), &epoch, &us));
    /* NULL safety */
    CHECK(!triada_wifi_ntp_parse_reply(NULL, 48, &epoch, &us));
}

static void test_http_date(void) {
    int64_t epoch = -1;
    CHECK(triada_wifi_http_date_parse("Tue, 29 Dec 2026 06:22:28 GMT", &epoch));
    CHECK(epoch == 1798525348LL);
    CHECK(triada_wifi_http_date_parse("Date: Tue, 29 Dec 2026 06:22:28 GMT", &epoch));
    CHECK(epoch == 1798525348LL);
    CHECK(triada_wifi_http_date_parse("Mon, 01 Jan 2024 00:00:00 GMT", &epoch));
    CHECK(epoch == 1704067200LL);
    /* leap year: 2024-02-29 */
    CHECK(triada_wifi_http_date_parse("Thu, 29 Feb 2024 12:34:56 GMT", &epoch));
    CHECK(epoch == 1709210096LL);
    /* 2038+ stays positive in int64 */
    CHECK(triada_wifi_http_date_parse("Wed, 01 Jan 2042 00:00:00 GMT", &epoch));
    CHECK(epoch > 2200000000LL);
    /* seconds field without GMT tolerated */
    CHECK(triada_wifi_http_date_parse("Tue, 29 Dec 2026 06:22:28", &epoch));
    CHECK(epoch == 1798525348LL);

    CHECK(!triada_wifi_http_date_parse(NULL, &epoch));
    CHECK(!triada_wifi_http_date_parse("Tue, 29 Dec 2026 06:22:28 GMT", NULL));
    CHECK(!triada_wifi_http_date_parse("garbage", &epoch));
    CHECK(!triada_wifi_http_date_parse("Tue, 32 Dec 2026 06:22:28 GMT", &epoch));
    CHECK(!triada_wifi_http_date_parse("Tue, 29 Foo 2026 06:22:28 GMT", &epoch));
    CHECK(!triada_wifi_http_date_parse("Tue, 29 Dec 2026 25:22:28 GMT", &epoch));
    CHECK(!triada_wifi_http_date_parse("Tue, 29 Dec 1999 06:22:28 GMT", &epoch));
    CHECK(!triada_wifi_http_date_parse("Tue, 29 Dec 2026 06:22:28 XXX", &epoch));
}

static void test_phone_time_query(void) {
    int64_t e = 0;
    CHECK(triada_wifi_http_query_time("/set?t=1798525348", &e));
    CHECK(e == 1798525348LL);
    CHECK(triada_wifi_http_query_time("/set?x=1&t=1798525348&y=2", &e) && e == 1798525348LL);
    CHECK(triada_wifi_http_query_time("/set?t=1798525348000", &e) && e == 1798525348LL); /* ms */
    CHECK(triada_wifi_http_query_time("/set?t=1577836800", &e) && e == 1577836800LL);
    CHECK(!triada_wifi_http_query_time("/set?t=123", &e)); /* before 2020 */
    CHECK(!triada_wifi_http_query_time("/set?t=abc", &e));
    CHECK(!triada_wifi_http_query_time("/set?t=", &e));
    CHECK(!triada_wifi_http_query_time("/set", &e));
    CHECK(!triada_wifi_http_query_time(NULL, &e));
    CHECK(!triada_wifi_http_query_time("/set?t=1798525348", NULL));
    CHECK(!triada_wifi_http_query_time("/set?t=99999999999999999999", &e));
    CHECK(!triada_wifi_http_query_time("/set?t=1798525348x", &e));
}

static void test_dns_catchall(void) {
    static const uint8_t q[] = {
        0x12, 0x34, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        /* connectivitycheck.gstatic.com */
        17,  'c', 'o', 'n', 'n', 'e', 'c', 't', 'i', 'v', 'i', 't', 'y', 'c', 'h', 'e', 'c', 'k',
        7,   'g', 's', 't', 'a', 't', 'i', 'c',
        3,   'c', 'o', 'm',
        0,   0x00, 0x01, 0x00, 0x01};
    uint8_t out[128];
    const uint8_t ip[4] = {192, 168, 4, 1};
    size_t n = triada_wifi_dns_reply(q, sizeof(q), ip, out, sizeof(out));
    CHECK(n == sizeof(q) + 16);
    if (n == sizeof(q) + 16) {
        CHECK(out[0] == 0x12 && out[1] == 0x34); /* ID copied */
        CHECK(out[2] == 0x81 && out[3] == 0x80); /* response, NOERROR */
        CHECK(out[4] == 0 && out[5] == 1);       /* QDCOUNT */
        CHECK(out[6] == 0 && out[7] == 1);       /* ANCOUNT 1 */
        CHECK(out[n - 16] == 0xC0 && out[n - 15] == 0x0C);
        CHECK(out[n - 14] == 0 && out[n - 13] == 1); /* TYPE A */
        CHECK(out[n - 12] == 0 && out[n - 11] == 1); /* CLASS IN */
        CHECK(out[n - 10] == 0 && out[n - 9] == 0 && out[n - 8] == 0 && out[n - 7] == 60);
        CHECK(out[n - 6] == 0 && out[n - 5] == 4);
        CHECK(out[n - 4] == 192 && out[n - 3] == 168 && out[n - 2] == 4 && out[n - 1] == 1);
    }
    /* AAAA query: NOERROR, no answers, same question echoed. */
    uint8_t q6[sizeof(q)];
    memcpy(q6, q, sizeof(q));
    q6[sizeof(q) - 3] = 28; /* QTYPE AAAA */
    n = triada_wifi_dns_reply(q6, sizeof(q6), ip, out, sizeof(out));
    CHECK(n == sizeof(q6));
    CHECK(out[7] == 0); /* ANCOUNT 0 */
    CHECK(out[3] == 0x80);
    /* compression pointer inside QNAME / truncated / response are rejected. */
    static const uint8_t ptrq[] = {0, 1, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0, 0xC0, 0x0C, 0, 1, 0, 1};
    CHECK(triada_wifi_dns_reply(ptrq, sizeof(ptrq), ip, out, sizeof(out)) == 0);
    static const uint8_t shortq[] = {0, 1, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0};
    CHECK(triada_wifi_dns_reply(shortq, sizeof(shortq), ip, out, sizeof(out)) == 0);
    static const uint8_t respq[] = {0, 1, 0x81, 0x80, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1};
    CHECK(triada_wifi_dns_reply(respq, sizeof(respq), ip, out, sizeof(out)) == 0);
    CHECK(triada_wifi_dns_reply(NULL, 12, ip, out, sizeof(out)) == 0);
    CHECK(triada_wifi_dns_reply(q, sizeof(q), ip, out, 8) == 0);
    CHECK(triada_wifi_dns_reply(q, sizeof(q), ip, out, sizeof(q) + 4) == 0); /* no room */
}

int main(void) {
    test_creds_normal();
    test_creds_quotes();
    test_creds_comments_crlf();
    test_creds_missing_password();
    test_creds_password_first();
    test_creds_utf8();
    test_creds_truncation();
    test_creds_hash_in_value();
    test_creds_utf8_bom();
    test_creds_invalid();
    test_creds_case_and_last_wins();
    test_deauth_frame_client();
    test_deauth_frame_broadcast();
    test_deauth_frame_invalid();
    test_frame_beacon();
    test_frame_data_tods();
    test_frame_data_fromds();
    test_frame_qos_wds_protected();
    test_frame_ctrl();
    test_frame_invalid();
    test_frame_station_rejects();
    test_mac_helpers();
    test_ntp_request();
    test_ntp_reply();
    test_http_date();
    test_phone_time_query();
    test_dns_catchall();

    printf("triada_wifi core tests: %d checks passed, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
