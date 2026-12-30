/* TriadaOS - triada_wifi: WiFi backend.
 *
 * STA connection from SD credentials (wifi.txt), SNTP time sync, network
 * scan (sorted by RSSI) and 802.11 deauthentication (promiscuous RX client
 * discovery + raw frame TX).
 *
 * Split per the project conventions:
 *   - triada_wifi_core.c : pure C11 logic (parses, frame builders/decoders),
 *     compiled on the host by tests/triada_wifi.
 *   - triada_wifi_esp.c  : ESP-IDF 5.4 implementation (esp_wifi, netif, SNTP,
 *     promiscuous RX, esp_wifi_80211_tx).
 *
 * The ESP-side API is lazy: triada_wifi_init() is optional; every radio
 * operation initializes the stack on demand if needed. Nothing ever connects
 * automatically - association happens only on an explicit
 * triada_wifi_connect() call.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Constants                                                           */
/* ------------------------------------------------------------------ */

#define TRIADA_WIFI_SSID_MAX_LEN 32u /* 802.11 SSID limit, octets */
#define TRIADA_WIFI_PASS_MAX_LEN 64u /* WPA(2/3) passphrase limit, octets */
#define TRIADA_WIFI_MAC_LEN 6u

/* Length of a minimal 802.11 deauthentication frame (MAC header + reason). */
#define TRIADA_WIFI_DEAUTH_FRAME_LEN 26u

/* Deauthentication reason code sent by triada_wifi_deauth*():
 * 7 = "Class 3 frame received from nonassociated station". */
#define TRIADA_WIFI_DEAUTH_REASON 7u

/* SNTP server used by triada_wifi_sntp_sync(). */
#define TRIADA_WIFI_SNTP_SERVER "pool.ntp.org"

/* Defaults applied when the caller passes 0 for the corresponding timeout. */
#define TRIADA_WIFI_CONNECT_TIMEOUT_DEFAULT_MS 15000u /* connect + DHCP */
#define TRIADA_WIFI_SNTP_TIMEOUT_DEFAULT_MS 10000u

/* Pacing between deauth frames inside one burst pass, milliseconds. */
#define TRIADA_WIFI_DEAUTH_TX_PERIOD_MS 5u

/* Raw wifi_auth_mode_t values as stored in triada_wifi_ap_t.authmode
 * (ESP-IDF enum, stable numeric order). */
enum {
    TRIADA_WIFI_AUTH_OPEN = 0,
    TRIADA_WIFI_AUTH_WEP = 1,
    TRIADA_WIFI_AUTH_WPA_PSK = 2,
    TRIADA_WIFI_AUTH_WPA2_PSK = 3,
    TRIADA_WIFI_AUTH_WPA_WPA2_PSK = 4,
    TRIADA_WIFI_AUTH_ENTERPRISE = 5,
    TRIADA_WIFI_AUTH_WPA3_PSK = 6,
    TRIADA_WIFI_AUTH_WPA2_WPA3_PSK = 7,
    TRIADA_WIFI_AUTH_WAPI_PSK = 8,
    TRIADA_WIFI_AUTH_OWE = 9,
};

/* 802.11 protocol-agnostic broadcast MAC (ff:ff:ff:ff:ff:ff). */
extern const uint8_t triada_wifi_mac_broadcast[TRIADA_WIFI_MAC_LEN];

/* ------------------------------------------------------------------ */
/* Pure helpers: credentials, 802.11 frames (host-testable)            */
/* ------------------------------------------------------------------ */

/* Parse `ssid=...` / `password=...` key/value text (SD wifi.txt format).
 *
 * Rules:
 *  - one `key=value` pair per line; keys are matched case-insensitively;
 *  - spaces/tabs around keys, values and lines are trimmed;
 *  - values may be wrapped in matching double or single quotes
 *    ("my net", 'pass'), the quotes are stripped;
 *  - lines whose first non-space character is '#' are comments; '#' inside a
 *    value is kept verbatim;
 *  - LF and CRLF line endings both work; values are copied as raw bytes, so
 *    UTF-8 (e.g. cyrillic) SSIDs pass through unchanged;
 *  - a missing `password=` line yields an empty password (open network);
 *  - later assignments overwrite earlier ones;
 *  - values longer than cap-1 bytes are truncated.
 *
 * Returns true when a non-empty SSID was found (password may be empty).
 * Clears both output buffers before parsing. */
bool triada_wifi_parse_creds(const char* text, char* ssid, size_t ssid_cap, char* pass, size_t pass_cap);

/* Build a 802.11 deauthentication frame (26 bytes):
 *   fc 0xC0 0x00 (mgmt, subtype 12 deauth), duration 0,
 *   addr1 = dest (target client or broadcast), addr2 = bssid,
 *   addr3 = bssid, sequence control 0, reason code, 0x00 reserved.
 * The sequence field is overwritten by the driver when the frame is sent
 * with esp_wifi_80211_tx(..., en_sys_seq = true).
 * Returns TRIADA_WIFI_DEAUTH_FRAME_LEN (26) or 0 on invalid arguments. */
size_t triada_wifi_build_deauth_frame(uint8_t out_frame[TRIADA_WIFI_DEAUTH_FRAME_LEN],
                                      const uint8_t dest[TRIADA_WIFI_MAC_LEN],
                                      const uint8_t bssid[TRIADA_WIFI_MAC_LEN],
                                      uint8_t reason);

/* 802.11 frame types (fc bits 2..3). */
enum {
    TRIADA_WIFI_FRAME_TYPE_MGMT = 0,
    TRIADA_WIFI_FRAME_TYPE_CTRL = 1,
    TRIADA_WIFI_FRAME_TYPE_DATA = 2,
    TRIADA_WIFI_FRAME_TYPE_RESERVED = 3,
};

/* Classification of one 802.11 MAC frame (pure function over a raw buffer).
 * addr1/addr2/addr3 follow the 802.11 naming (RA, TA, BSSID/DA/SA depending
 * on the ToDS/FromDS bits). For data frames header_len accounts for the
 * optional addr4 (+12), QoS control (+2) and HT control (+4) fields; for
 * management frames it is 24; for control frames it is left 0 (the layout is
 * subtype-specific). */
typedef struct {
    uint8_t type;    /* TRIADA_WIFI_FRAME_TYPE_* */
    uint8_t subtype; /* raw fc subtype nibble (e.g. 8 = beacon, 12 = deauth) */
    uint8_t to_ds;
    uint8_t from_ds;
    bool more_frag;
    bool retry;
    bool protected_frame;
    bool order;    /* fc Order bit */
    bool qos;      /* data frame with QoS control field (subtype bit 0x08) */
    bool has_addr4; /* WDS/4-address frame (ToDS && FromDS) */
    uint8_t addr1[TRIADA_WIFI_MAC_LEN];
    uint8_t addr2[TRIADA_WIFI_MAC_LEN];
    uint8_t addr3[TRIADA_WIFI_MAC_LEN];
    uint8_t addr4[TRIADA_WIFI_MAC_LEN]; /* valid only when has_addr4 */
    size_t header_len;                  /* MAC header length, see above */
} triada_wifi_frame_info_t;

/* Classify a raw 802.11 frame. Requires at least a 24-byte MAC header and
 * protocol version 0; returns false otherwise. Frames shorter than 24 bytes
 * (CTS/ACK etc.) are rejected. */
bool triada_wifi_parse_frame(const uint8_t* frame, size_t len, triada_wifi_frame_info_t* out);

/* Extract the (client STA, BSSID) pair of an associated data frame using the
 * ToDS/FromDS address rules:
 *   ToDS && !FromDS  -> sta = addr2 (TA), bssid = addr1
 *   !ToDS && FromDS  -> sta = addr1 (RA), bssid = addr2
 * Ad-hoc (neither) and WDS (both) frames, multicast/broadcast/zero STAs and
 * frames whose STA equals the BSSID yield false. */
bool triada_wifi_frame_station(const triada_wifi_frame_info_t* info,
                               uint8_t out_sta[TRIADA_WIFI_MAC_LEN],
                               uint8_t out_bssid[TRIADA_WIFI_MAC_LEN]);

/* True when mac is a usable unicast client address: not multicast/broadcast
 * (bit 0 of the first octet clear) and not all-zero. */
bool triada_wifi_mac_is_client(const uint8_t mac[TRIADA_WIFI_MAC_LEN]);

/* Byte-wise MAC comparison; NULL arguments are never equal. */
bool triada_wifi_mac_equal(const uint8_t a[TRIADA_WIFI_MAC_LEN], const uint8_t b[TRIADA_WIFI_MAC_LEN]);

/* ------------------------------------------------------------------ */
/* Radio lifecycle                                                     */
/* ------------------------------------------------------------------ */

/* Bring up the WiFi stack: NVS flash init, esp_netif_init, default event
 * loop, default STA netif, esp_wifi_init (STA mode, RAM storage) and
 * esp_wifi_start. Idempotent; does NOT connect to any network. */
bool triada_wifi_init(void);

/* Tear the radio down (disconnect, promiscuous off, esp_wifi_stop/deinit).
 * Safe to call when never initialized. The netif/event loop survive so a
 * later triada_wifi_init() re-creates the driver. */
void triada_wifi_deinit(void);

/* ------------------------------------------------------------------ */
/* Connection (ARCH.md section 5.4 contract)                           */
/* ------------------------------------------------------------------ */

/* Connect as STA and wait for association + DHCP lease. WPA/WPA2/WPA3 and
 * open networks are supported (empty pass = open). timeout_ms covers the
 * whole sequence including DHCP; 0 selects the default (15 s). Returns true
 * only when an IP was obtained. */
bool triada_wifi_connect(const char* ssid, const char* pass, uint32_t timeout_ms);

/* Leave the current association (no-op when not connected). Also stops
 * promiscuous mode. */
void triada_wifi_disconnect(void);

/* True when associated AND an IP address was obtained. */
bool triada_wifi_is_connected(void);

/* Raw WIFI_REASON_* code of the last disconnect event (0 while connected /
 * none). Useful to distinguish "wrong password" (e.g. reason 15) from
 * "AP not found" (201). */
uint8_t triada_wifi_last_disconnect_reason(void);

/* Synchronize the system clock while connected. Chains numeric NTP servers
 * (Cloudflare, Google, NIST), pool.ntp.org via DNS, then plain-HTTP Date
 * probes (1.1.1.1 / 1.0.0.1) as a fallback when UDP/123 is filtered.
 * timeout_ms bounds the whole budget (0 -> 10 s). Sets the clock via
 * settimeofday on success. */
bool triada_wifi_sntp_sync(uint32_t timeout_ms);

/* ------------------------------------------------------------------ */
/* Time sync helpers (host-testable wire parsing + ESP probes)          */
/* ------------------------------------------------------------------ */

/* Build a 48-byte NTPv4 client request (VN=4, mode=3). */
void triada_wifi_ntp_build_request(uint8_t pkt[48]);

/* Parse an NTP server reply: mode=4, stratum 1..15, transmit timestamp
 * after 2020-01-01. Fills Unix epoch seconds and optional microseconds. */
bool triada_wifi_ntp_parse_reply(const uint8_t pkt[48], size_t len, int64_t* out_epoch, uint32_t* out_us);

/* Parse an HTTP Date header value ("Tue, 29 Dec 2026 06:22:28 GMT", optional
 * "Date:" prefix) into Unix epoch seconds (UTC). */
bool triada_wifi_http_date_parse(const char* value, int64_t* out_epoch);

/* One non-blocking UDP NTP exchange with host (IPv4 literal or DNS name),
 * timeout_ms budget (0 -> 1500). Requires an active connection. Does NOT
 * modify the system clock. */
bool triada_wifi_ntp_query(const char* host, uint32_t timeout_ms, int64_t* out_epoch, uint32_t* out_us);

/* Plain-HTTP time probe: TCP connect to host:port (numeric IP skips DNS),
 * GET / and read the Date response header. Used as a fallback when UDP/123
 * is filtered. Does NOT modify the system clock. */
bool triada_wifi_http_time_query(const char* host, uint16_t port, uint32_t timeout_ms, int64_t* out_epoch);

/* Apply a Unix epoch to the system clock (settimeofday) and verify it took. */
bool triada_wifi_set_epoch(int64_t epoch, uint32_t usec);

/* Human-readable link summary ("ip=... gw=... dns=...") for logs/screens. */
bool triada_wifi_describe_link(char* out, size_t cap);

/* Short reason of the last failed NTP/HTTP probe ("timeout", "resolve failed",
 * "send err 113", ...), for the sync screen log. Never NULL ("" initially). */
const char* triada_wifi_last_net_error(void);

/* ------------------------------------------------------------------ */
/* Scan                                                                */
/* ------------------------------------------------------------------ */

/* Scan result entry (contract layout; authmode holds the raw
 * wifi_auth_mode_t value, see TRIADA_WIFI_AUTH_*). */
typedef struct {
    char ssid[33];
    int8_t rssi;
    uint8_t channel;
    uint8_t authmode;
} triada_wifi_ap_t;

/* Active scan of all channels; out[] sorted by RSSI descending.
 * Returns the number of entries written (0..max) or -1 on failure. */
int triada_wifi_scan(triada_wifi_ap_t* out, size_t max);

/* Extended scan entry: contract fields plus the AP BSSID (needed by the
 * deauth API). */
typedef struct {
    triada_wifi_ap_t ap;
    uint8_t bssid[TRIADA_WIFI_MAC_LEN];
} triada_wifi_ap_ext_t;

/* Same scan as triada_wifi_scan but also fills bssid[]. */
int triada_wifi_scan_ex(triada_wifi_ap_ext_t* out, size_t max);

/* ------------------------------------------------------------------ */
/* Deauthentication (ARCH.md section 5.4 contract)                     */
/* ------------------------------------------------------------------ */

/* Listen on the target AP's channel (resolved via a fresh scan) in
 * promiscuous mode and collect client MACs associated with bssid, from
 * observed data frames (ToDS/FromDS rules). listen_ms bounds the capture
 * window; 0 performs a single minimal pass. Writes at most max_clients MACs
 * into clients[i][6]; returns the number of distinct clients discovered
 * (which may exceed max_clients, in which case only max_clients are
 * written) or -1 on failure (bad args, radio not available, BSSID not seen
 * in the scan). Disconnects the STA and stops promiscuous mode afterwards. */
int triada_wifi_ap_clients(const uint8_t bssid[TRIADA_WIFI_MAC_LEN],
                           uint8_t (*clients)[TRIADA_WIFI_MAC_LEN],
                           size_t max_clients,
                           uint32_t listen_ms);

/* Deauthentication burst against the AP named by bssid (spoofed as the
 * transmitter) targeting the given clients. clients is a flat array of
 * count * 6 bytes; pass NULL (or count 0) to send broadcast-client deauth
 * frames. The AP channel is resolved via a fresh scan; without the AP in
 * the scan results the call fails with -1.
 * Sends reason-7 deauth frames every TRIADA_WIFI_DEAUTH_TX_PERIOD_MS until
 * burst_ms elapsed (0 = single pass over all targets). Returns the number
 * of frames successfully queued, or -1 on failure. Leaves the STA
 * disconnected and promiscuous mode off. */
int triada_wifi_deauth(const uint8_t bssid[TRIADA_WIFI_MAC_LEN],
                       const uint8_t* clients,
                       size_t count,
                       uint32_t burst_ms);

/* Same as triada_wifi_deauth but with an explicitly known channel (e.g.
 * from triada_wifi_scan_ex), skipping the extra channel lookup scan. */
int triada_wifi_deauth_ex(const uint8_t bssid[TRIADA_WIFI_MAC_LEN],
                          uint8_t channel,
                          const uint8_t* clients,
                          size_t count,
                          uint32_t burst_ms);

/* ------------------------------------------------------------------ */
/* Local setup hotspot (SoftAP + phone time sync)                      */
/* ------------------------------------------------------------------ */

/* Address of the local setup hotspot (AP netif default). */
#define TRIADA_WIFI_AP_ADDR "192.168.4.1"

/* Parse the phone timestamp out of an HTTP request target such as
 * "/set?t=1798525348" (Unix seconds; values >= 1e12 are treated as
 * milliseconds). Accepted range: 2020-01-01 .. 2100-01-01 UTC. */
bool triada_wifi_http_query_time(const char* target, int64_t* out_epoch);

/* Build a DNS reply for a query received on the setup hotspot: every A
 * query resolves to ip4[4] (network order), other query types get NOERROR
 * with no answers. Returns the reply length, or 0 when the packet is not a
 * standard query or does not fit into out. */
size_t triada_wifi_dns_reply(const uint8_t* query,
                             size_t len,
                             const uint8_t ip4[4],
                             uint8_t* out,
                             size_t cap);

/* Start an open SoftAP `ssid` (address 192.168.4.1) serving a small page on
 * port 80 (plus a DNS catch-all so phones pop the captive portal). The page
 * submits the phone's clock to /set?t=<epoch>; the device applies it to the
 * system clock. Returns true when the AP and both sockets are up. */
bool triada_wifi_ap_start(const char* ssid);

/* Stop the setup hotspot and services, returning the radio to STA mode. */
void triada_wifi_ap_stop(void);

/* True while the setup hotspot is running. */
bool triada_wifi_ap_running(void);

/* Non-blocking service pump for the setup hotspot: answers pending DNS
 * queries and HTTP requests. Returns true when a phone time was applied to
 * the system clock (written to *out_epoch when non-NULL). */
bool triada_wifi_ap_poll(int64_t* out_epoch);

/* Short last-activity text for the UI ("waiting for phone", "phone opened
 * page", "time set from phone"). Never NULL. */
const char* triada_wifi_ap_status(void);

#ifdef __cplusplus
}
#endif
