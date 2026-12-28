# triada_wifi

WiFi backend for TriadaOS: SD credentials (`wifi.txt`) parsing, STA
connect/disconnect (WPA/WPA2/WPA3 + open), SNTP time sync, network scan
(sorted by RSSI) and 802.11 deauthentication (promiscuous RX client
discovery + raw frame TX via `esp_wifi_80211_tx`).

## Files

| File | Purpose |
|---|---|
| `include/triada_wifi.h` | Public API (no ESP-IDF types leak into it) |
| `src/triada_wifi_core.c` | Pure C11: credential parser, deauth frame builder, 802.11 frame classifier — host-testable |
| `src/triada_wifi_esp.c` | ESP-IDF 5.4 implementation: esp_wifi/netif/NVS/SNTP, promiscuous RX, raw TX |
| `../../tests/triada_wifi/` | MSVC host tests for the core |

## API

Contract functions (ARCH.md §5.4, signatures unchanged):

```c
bool triada_wifi_parse_creds(const char* text, char* ssid, size_t ssid_cap,
                             char* pass, size_t pass_cap);
bool triada_wifi_connect(const char* ssid, const char* pass, uint32_t timeout_ms);
void triada_wifi_disconnect(void);
bool triada_wifi_is_connected(void);
bool triada_wifi_sntp_sync(uint32_t timeout_ms);

typedef struct { char ssid[33]; int8_t rssi; uint8_t channel; uint8_t authmode; } triada_wifi_ap_t;
int  triada_wifi_scan(triada_wifi_ap_t* out, size_t max); /* RSSI desc, count or -1 */

int  triada_wifi_ap_clients(const uint8_t bssid[6], uint8_t (*clients)[6],
                            size_t max_clients, uint32_t listen_ms);
int  triada_wifi_deauth(const uint8_t bssid[6], const uint8_t* clients,
                        size_t count, uint32_t burst_ms);
```

Additions (allowed by the contract):

- `triada_wifi_init()` / `triada_wifi_deinit()` — explicit radio lifecycle.
  Every radio function also lazy-inits on first use, so calling init is
  optional. Nothing connects automatically.
- `triada_wifi_ap_ext_t` + `triada_wifi_scan_ex()` — scan results with the
  AP BSSID (the deauth API needs a BSSID; feed it from here).
- `triada_wifi_deauth_ex(bssid, channel, ...)` — burst with an explicitly
  known channel, skipping the extra channel-lookup scan.
- `triada_wifi_last_disconnect_reason()` — raw `WIFI_REASON_*` code of the
  last disconnect (15 = wrong password, 201 = no AP found, ...).
- Frame helpers (pure, in core): `triada_wifi_build_deauth_frame()`,
  `triada_wifi_parse_frame()`, `triada_wifi_frame_station()`,
  `triada_wifi_mac_is_client()`, `triada_wifi_mac_equal()`,
  `triada_wifi_mac_broadcast[]`, constants (`TRIADA_WIFI_DEAUTH_REASON` 7,
  `TRIADA_WIFI_DEAUTH_FRAME_LEN` 26, authmode enum, default timeouts).

### Typical flows

```c
/* 1) SNTP: read /ext/triadaos/wifi.txt, connect, sync clock */
char ssid[33], pass[65];
triada_wifi_parse_creds(sd_file_text, ssid, sizeof(ssid), pass, sizeof(pass));
if (triada_wifi_connect(ssid, pass, 15000)) {
    triada_wifi_sntp_sync(10000);       /* system clock set via pool.ntp.org */
    triada_wifi_disconnect();
}

/* 2) Scan and show networks (RSSI-sorted) */
triada_wifi_ap_t aps[20];
int n = triada_wifi_scan(aps, 20);

/* 3) Deauth: scan_ex -> client list -> burst */
triada_wifi_ap_ext_t targets[20];
int m = triada_wifi_scan_ex(targets, 20);
uint8_t clients[32][6];
int nc = triada_wifi_ap_clients(targets[0].bssid, clients, 32, 3000);
triada_wifi_deauth_ex(targets[0].bssid, targets[0].ap.channel,
                      (const uint8_t*)clients, nc, 5000);
/* triada_wifi_deauth(...) works too but re-scans to resolve the channel */
```

Blocking behavior: `connect` waits up to `timeout_ms` (association + DHCP),
`scan` ~2 s, `ap_clients` `listen_ms`, `deauth` `burst_ms`. Call them from a
worker/UI task, not from `app_main`'s way of anything timing-critical. A
mutex serializes radio operations inside the component.

## wifi.txt format

Path used by TriadaOS: `/ext/triadaos/wifi.txt`.

```
# TriadaOS WiFi credentials
ssid=HomeNet
password=secret123

# UTF-8 and quotes work too:
#   ssid="Мой Роутер"
#   password='p@ss w0rd'
```

Rules: one `key=value` per line (`ssid`, `password`, case-insensitive);
spaces trimmed; matching `'`/`"` quotes stripped; lines starting with `#`
are comments (a `#` inside a value is kept); missing `password=` = empty
password (open network); UTF-8 bytes pass through; values are truncated to
32/64 bytes; later assignments win. Returns true when a non-empty SSID was
found.

## sdkconfig requirements

Standard ESP-IDF 5.4.1 defaults suffice, with these notes:

- WiFi is on by default (`CONFIG_ESP_WIFI_ENABLED`); the component uses STA
  mode only. `esp_wifi_set_storage(WIFI_STORAGE_RAM)` keeps credentials out
  of NVS.
- SNTP needs `CONFIG_LWIP_SNTP_MAX_SERVERS >= 1` (default 1 in fresh
  sdkconfigs; the reference Triada build sets it). Without it
  `esp_netif_sntp_init()` fails to link/enable.
- WPA3: `CONFIG_ESP_WIFI_ENABLE_WPA3_SAE` (default y). The connect config
  sets `sae_pwe_h2e = WPA3_SAE_PWE_BOTH` and PMF capable/optional, so
  WPA2/WPA3 transition APs work.
- `nvs_flash` is initialized (with erase-retry on stale pages) by
  `triada_wifi_init()`; no app-level NVS setup needed.
- Deauth needs no extra sdkconfig in IDF 5.4: `esp_wifi_80211_tx` is a
  public API. If a future IDF gates it, the call lives only in
  `triada_wifi_esp.c`.
- RAM: the WiFi driver needs several KB of internal DMA memory. Avoid
  keeping BLE up simultaneously on tight builds (see PLAN.md risk notes).

## Deauth implementation notes

Frame format (26 bytes, built by `triada_wifi_build_deauth_frame`):

```
byte  0-1   fc 0xC0 0x00      mgmt, subtype 12 (deauthentication)
byte  2-3   duration 0
byte  4-9   addr1 = RA        target client MAC (or ff:ff:ff:ff:ff:ff)
byte 10-15  addr2 = TA        spoofed AP = target BSSID
byte 16-21  addr3 = BSSID     target BSSID
byte 22-23  sequence control  0 (driver overwrites: en_sys_seq = true)
byte 24-25  reason code 7 + 0 ("Class 3 frame from nonassociated STA")
```

Sequence, per target client (or one broadcast-client frame when no client
list is given), paced `TRIADA_WIFI_DEAUTH_TX_PERIOD_MS` (5 ms) apart until
`burst_ms` elapses. Clients spoofed as the AP only accept deauth frames
whose TA/BSSID fields carry the real BSSID — a broadcast TA is ignored by
clients, which is why the BSSID is always filled.

Client discovery: the AP channel is resolved from a scan, the radio locks
onto that channel, promiscuous RX (data-frame filter) collects data frames
and `triada_wifi_frame_station()` extracts the associated STA using the
802.11 ToDS/FromDS rules (ToDS: sta=TA/bss=RA, FromDS: sta=RA/bss=TA;
ad-hoc, WDS, multicast and STA==BSSID frames are skipped). Frames seen by
the promiscuous callback are pushed into a 32-entry ring and deduplicated
by the capturing task.

Limitations and caveats:

- The STA association is dropped before capture/burst and left down
  afterwards (SNTP/connect must be re-run explicitly). Promiscuous mode and
  raw TX cannot share the radio with a connected STA.
- Client discovery is passive: a client shows up only if it transmits on
  the AP channel during `listen_ms` (mostly-idle phones may need a few
  seconds). Max 32 distinct MACs per capture.
- `esp_wifi_80211_tx` requires the WiFi driver started (STA interface up);
  promiscuous mode is enabled during the burst to keep the radio parked on
  the attack channel. On ESP_ERR_NO_MEM (TX ring full) the frame is retried
  up to 3 times.
- Channels are limited by the regional driver config (1..13 here, 14 rarely
  allowed). `deauth` returns -1 when the target BSSID was not in the scan
  results (unknown channel); use `deauth_ex` if you already know it.
- Deauth does not affect WPA3-SAE-only clients in all cases and is blocked
  by 802.11 "protected management frames required" (PMF mandatory) APs —
  standard limitation of unencrypted management frames.
- `esp_wifi_scan_get_ap_records` consumes driver-internal scan memory;
  leftover records are released with `esp_wifi_clear_ap_list()`.

## Host tests

`tests/triada_wifi/run_tests.bat` builds the core with MSVC (`cl /std:c11
/W4`, no VLAs/strdup used) and runs 113 checks: credentials parser
(normal, quotes, comments, CRLF, missing password, UTF-8/cyrillic,
truncation, invalid args, last-wins), deauth frame bytes (client +
broadcast + invalid args + classifier round-trip), frame classification
(beacon, ToDS/FromDS data, QoS, WDS, protected, RTS, rejects) and MAC
helpers. ESP-specific code is intentionally not compiled on the host.
