/* TriadaOS - triada_wifi ESP-IDF 5.4 implementation.
 *
 * All ESP-specific code lives here: NVS/netif/event-loop bring-up, STA
 * association (WPA/WPA2/WPA3 + open), SNTP synchronization, blocking scan
 * sorted by RSSI, promiscuous client discovery and raw 802.11 deauth TX.
 * The pure helpers (credentials parsing, frame build/classify) come from
 * triada_wifi_core.c.
 *
 * State policy:
 *  - nothing connects automatically; association happens only inside
 *    triada_wifi_connect();
 *  - a public mutex serializes radio operations (connect / scan / promiscuous
 *    capture / deauth burst);
 *  - deauth and client capture first leave any STA association, pin the
 *    channel, and restore promiscuous-off afterwards. */

#include "triada_wifi.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "lwip/ip_addr.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include <sys/time.h>

#define TAG "triada_wifi"

/* Last probe failure reason, shown on the WiFi time-sync screen. */
static char s_net_err[40];

static void net_err_set(const char* reason) {
    snprintf(s_net_err, sizeof(s_net_err), "%s", reason ? reason : "");
}

static void net_err_errno(const char* what, int err) {
    snprintf(s_net_err, sizeof(s_net_err), "%s err %d", what, err);
}

const char* triada_wifi_last_net_error(void) {
    return s_net_err;
}

#define LOCK_TIMEOUT_MS 5000
#define CONNECT_POLL_MS 50
#define CONNECT_MAX_RETRIES 3
#define CLIENT_RING_SIZE 32   /* promiscuous RX callback -> listener ring */
#define CLIENT_TRACKED_MAX 32 /* distinct client MACs kept per capture */
#define CLIENT_POLL_MS 25     /* listener drain period */
#define DEAUTH_TX_RETRY 3     /* retries on ESP_ERR_NO_MEM (TX ring full) */

/* Bits used by the connect wait loop. */
#define EV_CONNECTED (1U << 0)
#define EV_GOT_IP (1U << 1)

typedef struct {
    uint8_t mac[TRIADA_WIFI_MAC_LEN];
    int8_t rssi;
} client_evt_t;

static SemaphoreHandle_t s_lock;
static EventGroupHandle_t s_events;
static esp_netif_t* s_netif_sta;
static bool s_wifi_inited; /* esp_wifi_init() done */
static bool s_started;     /* esp_wifi_start() done */
static volatile bool s_sta_connected;
static volatile bool s_got_ip;
static volatile uint8_t s_last_reason;

/* Shared state of the promiscuous client capture. rx_cb runs in the WiFi
 * task (single producer), the capturing task drains (single consumer). */
static struct {
    uint8_t target_bssid[TRIADA_WIFI_MAC_LEN];
    bool filter_active;
    client_evt_t ring[CLIENT_RING_SIZE];
    volatile uint32_t ring_rd;
    volatile uint32_t ring_wr;
    uint8_t list[CLIENT_TRACKED_MAX][TRIADA_WIFI_MAC_LEN];
    int list_count;
} s_clients;

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

/* Disconnect reasons that mean "credentials are wrong / AP refuses us":
 * retrying the same association cannot succeed. */
static bool reason_is_auth_fail(uint8_t reason) {
    switch (reason) {
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_MIC_FAILURE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_GROUP_KEY_UPDATE_TIMEOUT:
    case WIFI_REASON_IE_IN_4WAY_DIFFERS:
    case WIFI_REASON_802_1X_AUTH_FAILED:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_CONNECTION_FAIL:
    case WIFI_REASON_ASSOC_FAIL:
        return true;
    default:
        return false;
    }
}

/* Local-leave reasons produced by our own esp_wifi_disconnect() call. */
static bool reason_is_local_leave(uint8_t reason) {
    return reason == WIFI_REASON_AUTH_LEAVE || reason == WIFI_REASON_ASSOC_LEAVE ||
           reason == WIFI_REASON_STA_LEAVING;
}

/* Reset association state and return the radio to a clean background STA.
 * Called with s_lock held (or from init where the lock is irrelevant). */
static void disconnect_locked(void) {
    esp_wifi_set_promiscuous(false);
    esp_wifi_set_promiscuous_rx_cb(NULL);
    const wifi_promiscuous_filter_t all = {
        .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_CTRL |
                       WIFI_PROMIS_FILTER_MASK_DATA,
    };
    esp_wifi_set_promiscuous_filter(&all);
    esp_wifi_disconnect();
    s_sta_connected = false;
    s_got_ip = false;
    s_last_reason = 0;
    if (s_events) {
        xEventGroupClearBits(s_events, EV_CONNECTED | EV_GOT_IP);
    }
}

static void wifi_event_handler(void* arg, esp_event_base_t base, int32_t id, void* data) {
    (void)arg;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_CONNECTED) {
            s_sta_connected = true;
            s_last_reason = 0;
            if (s_events) {
                xEventGroupSetBits(s_events, EV_CONNECTED);
            }
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            const wifi_event_sta_disconnected_t* d = (const wifi_event_sta_disconnected_t*)data;
            s_sta_connected = false;
            s_got_ip = false;
            s_last_reason = d ? d->reason : (uint8_t)WIFI_REASON_UNSPECIFIED;
            if (s_events) {
                xEventGroupClearBits(s_events, EV_CONNECTED | EV_GOT_IP);
            }
            ESP_LOGI(TAG, "sta disconnected, reason=%u", (unsigned)s_last_reason);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t* d = (const ip_event_got_ip_t*)data;
        s_got_ip = true;
        if (s_events) {
            xEventGroupSetBits(s_events, EV_GOT_IP);
        }
        ESP_LOGI(TAG, "sta got ip: " IPSTR, IP2STR(&d->ip_info.ip));
    }
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

bool triada_wifi_init(void) {
    if (s_started) {
        return true;
    }
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    if (!s_lock) {
        return false;
    }
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_TIMEOUT_MS)) != pdTRUE) {
        return false;
    }
    if (s_started) { /* raced with another caller */
        xSemaphoreGive(s_lock);
        return true;
    }

    /* NVS: the WiFi driver persists calibration/base MAC data there. */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init: %s", esp_err_to_name(err));
        xSemaphoreGive(s_lock);
        return false;
    }

    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_netif_init: %s", esp_err_to_name(err));
        xSemaphoreGive(s_lock);
        return false;
    }

    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "event loop: %s", esp_err_to_name(err));
        xSemaphoreGive(s_lock);
        return false;
    }

    if (!s_netif_sta) {
        s_netif_sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (!s_netif_sta) {
            s_netif_sta = esp_netif_create_default_wifi_sta();
        }
    }
    if (!s_netif_sta) {
        ESP_LOGE(TAG, "cannot create STA netif");
        xSemaphoreGive(s_lock);
        return false;
    }

    if (!s_events) {
        s_events = xEventGroupCreate();
    }
    if (!s_events) {
        xSemaphoreGive(s_lock);
        return false;
    }

    if (!s_wifi_inited) {
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        err = esp_wifi_init(&cfg);
        if (err == ESP_ERR_WIFI_INIT_STATE) {
            err = ESP_OK; /* already initialized elsewhere */
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_wifi_init: %s", esp_err_to_name(err));
            xSemaphoreGive(s_lock);
            return false;
        }
        s_wifi_inited = true;
        esp_wifi_set_storage(WIFI_STORAGE_RAM);
    }

    /* Register before esp_wifi_start() so WIFI_EVENT_STA_START is seen. */
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL);

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set mode: %s", esp_err_to_name(err));
        xSemaphoreGive(s_lock);
        return false;
    }

    err = esp_wifi_start();
    if (err != ESP_OK && err != ESP_ERR_WIFI_STATE) {
        ESP_LOGE(TAG, "esp_wifi_start: %s", esp_err_to_name(err));
        xSemaphoreGive(s_lock);
        return false;
    }
    /* Request the PHY maximum; the driver clamps to the configured ceiling. */
    esp_wifi_set_max_tx_power(84);
    /* Modem sleep adds latency/drops on UDP (NTP, DNS); keep the radio awake. */
    esp_wifi_set_ps(WIFI_PS_NONE);

    s_started = true;
    ESP_LOGI(TAG, "wifi started (sta mode, no auto-connect)");
    xSemaphoreGive(s_lock);
    return true;
}

void triada_wifi_deinit(void) {
    if (!s_lock) {
        return;
    }
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_TIMEOUT_MS)) != pdTRUE) {
        return;
    }
    if (s_started) {
        esp_wifi_set_promiscuous(false);
        esp_wifi_set_promiscuous_rx_cb(NULL);
        esp_wifi_disconnect();
        esp_wifi_stop();
        esp_err_t err = esp_wifi_deinit();
        if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_INIT) {
            ESP_LOGW(TAG, "esp_wifi_deinit: %s", esp_err_to_name(err));
        }
        s_wifi_inited = false;
        s_started = false;
    }
    s_sta_connected = false;
    s_got_ip = false;
    s_last_reason = 0;
    if (s_events) {
        xEventGroupClearBits(s_events, EV_CONNECTED | EV_GOT_IP);
    }
    xSemaphoreGive(s_lock);
}

static bool ensure_started(void) {
    return s_started ? true : triada_wifi_init();
}

/* ------------------------------------------------------------------ */
/* Connection                                                          */
/* ------------------------------------------------------------------ */

bool triada_wifi_connect(const char* ssid, const char* pass, uint32_t timeout_ms) {
    if (!ssid || ssid[0] == '\0') {
        return false;
    }
    const size_t ssid_len = strnlen(ssid, TRIADA_WIFI_SSID_MAX_LEN + 1);
    if (ssid_len > TRIADA_WIFI_SSID_MAX_LEN) {
        return false;
    }
    const size_t pass_len = pass ? strnlen(pass, TRIADA_WIFI_PASS_MAX_LEN + 1) : 0;
    if (pass_len > TRIADA_WIFI_PASS_MAX_LEN) {
        return false;
    }
    if (timeout_ms == 0) {
        timeout_ms = TRIADA_WIFI_CONNECT_TIMEOUT_DEFAULT_MS;
    }
    if (!ensure_started()) {
        return false;
    }
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_TIMEOUT_MS)) != pdTRUE) {
        return false;
    }

    bool ok = false;

    /* Leave any previous association first (also drops promiscuous mode). */
    disconnect_locked();
    vTaskDelay(pdMS_TO_TICKS(100));

    wifi_config_t wifi_cfg;
    memset(&wifi_cfg, 0, sizeof(wifi_cfg));
    memcpy(wifi_cfg.sta.ssid, ssid, ssid_len);
    if (pass_len > 0) {
        memcpy(wifi_cfg.sta.password, pass, pass_len);
        /* Minimum-security threshold only: the AP decides what is actually
         * negotiated (WPA/WPA2/WPA3). WIFI_AUTH_WPA_WPA2_PSK ranks above
         * plain WPA2 in the IDF enum and makes ordinary WPA2 APs fail with
         * "no AP found with compatible security"; WPA_PSK is the safe floor. */
        wifi_cfg.sta.threshold.authmode = WIFI_AUTH_WPA_PSK;
    } else {
        wifi_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    }
    /* PMF-capable-but-optional supports WPA2/WPA3 transition networks. */
    wifi_cfg.sta.pmf_cfg.capable = true;
    wifi_cfg.sta.pmf_cfg.required = false;
    /* Accept both SAE password-element methods for WPA3 + transition APs. */
    wifi_cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg);
    if (err == ESP_OK) {
        s_last_reason = 0;
        s_sta_connected = false;
        s_got_ip = false;
        xEventGroupClearBits(s_events, EV_CONNECTED | EV_GOT_IP);
        err = esp_wifi_connect();
    }

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "connect setup failed: %s", esp_err_to_name(err));
        xSemaphoreGive(s_lock);
        return false;
    }

    /* Wait for association + DHCP lease inside the caller's budget. */
    const TickType_t start = xTaskGetTickCount();
    const TickType_t budget = pdMS_TO_TICKS(timeout_ms);
    int retries = 0;
    for (;;) {
        const EventBits_t bits = xEventGroupGetBits(s_events);
        if ((bits & (EV_CONNECTED | EV_GOT_IP)) == (EV_CONNECTED | EV_GOT_IP)) {
            ok = true;
            break;
        }
        if (reason_is_auth_fail(s_last_reason)) {
            break; /* credentials rejected: retries cannot help */
        }
        if (!s_sta_connected && s_last_reason != 0 && !reason_is_local_leave(s_last_reason) &&
            retries < CONNECT_MAX_RETRIES) {
            retries++; /* driver gave up early (e.g. NO_AP_FOUND): retry */
            s_last_reason = 0;
            esp_wifi_connect();
        }
        if ((xTaskGetTickCount() - start) >= budget) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(CONNECT_POLL_MS));
    }

    if (!ok) {
        disconnect_locked(); /* drop the half-open association */
        ESP_LOGW(TAG, "connect failed (last reason=%u)", (unsigned)s_last_reason);
    } else {
        esp_wifi_set_ps(WIFI_PS_NONE);
        char link[128];
        if (triada_wifi_describe_link(link, sizeof(link))) {
            ESP_LOGI(TAG, "connected: %s", link);
        }
    }
    xSemaphoreGive(s_lock);
    return ok;
}

void triada_wifi_disconnect(void) {
    if (!s_started || !s_lock) {
        return;
    }
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_TIMEOUT_MS)) != pdTRUE) {
        return;
    }
    disconnect_locked();
    xSemaphoreGive(s_lock);
}

bool triada_wifi_is_connected(void) {
    return s_started && s_sta_connected && s_got_ip;
}

uint8_t triada_wifi_last_disconnect_reason(void) {
    return s_last_reason;
}

/* ------------------------------------------------------------------ */
/* Time sync: NTP over UDP + plain-HTTP Date fallback                  */
/* ------------------------------------------------------------------ */

#define SNTP_NTP_PORT 123

/* Resolve IPv4 literal or DNS name into dst (port applied). */
static bool net_resolve(const char* host, uint16_t port, int socktype, struct sockaddr_in* out) {
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    ip_addr_t ip;
    if (ipaddr_aton(host, &ip)) {
        dst.sin_addr.s_addr = ip.u_addr.ip4.addr;
    } else {
        char svc[8];
        snprintf(svc, sizeof(svc), "%u", (unsigned)port);
        struct addrinfo hints;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = socktype;
        struct addrinfo* res = NULL;
        if (getaddrinfo(host, svc, &hints, &res) != 0 || res == NULL) {
            return false;
        }
        const struct sockaddr_in* sin = (const struct sockaddr_in*)res->ai_addr;
        dst.sin_addr = sin->sin_addr;
        dst.sin_port = sin->sin_port;
        freeaddrinfo(res);
    }
    *out = dst;
    return true;
}

bool triada_wifi_describe_link(char* out, size_t cap) {
    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    if (s_netif_sta == NULL) {
        return false;
    }
    esp_netif_ip_info_t ip;
    memset(&ip, 0, sizeof(ip));
    if (esp_netif_get_ip_info(s_netif_sta, &ip) != ESP_OK || ip.ip.addr == 0) {
        return false;
    }
    int n = snprintf(out, cap, "ip=" IPSTR " gw=" IPSTR, IP2STR(&ip.ip), IP2STR(&ip.gw));
    esp_netif_dns_info_t dns;
    memset(&dns, 0, sizeof(dns));
    if (esp_netif_get_dns_info(s_netif_sta, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK &&
        dns.ip.type == ESP_IPADDR_TYPE_V4) {
        if (n > 0 && (size_t)n < cap) {
            snprintf(out + n, cap - (size_t)n, " dns=" IPSTR, IP2STR(&dns.ip.u_addr.ip4));
        }
    }
    return true;
}

bool triada_wifi_ntp_query(const char* host, uint32_t timeout_ms, int64_t* out_epoch, uint32_t* out_us) {
    if (host == NULL || out_epoch == NULL) {
        return false;
    }
    net_err_set("");
    if (!triada_wifi_is_connected()) {
        net_err_set("wifi not connected");
        ESP_LOGW(TAG, "NTP %s: wifi not connected", host);
        return false;
    }
    if (timeout_ms == 0) {
        timeout_ms = 1500;
    }
    struct sockaddr_in dst;
    if (!net_resolve(host, SNTP_NTP_PORT, SOCK_DGRAM, &dst)) {
        net_err_set("resolve failed");
        ESP_LOGW(TAG, "NTP %s: cannot resolve", host);
        return false;
    }
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        net_err_errno("socket", errno);
        ESP_LOGW(TAG, "NTP %s: socket failed (errno=%d)", host, errno);
        return false;
    }
    int fl = fcntl(sock, F_GETFL, 0);
    if (fl >= 0) {
        fcntl(sock, F_SETFL, fl | O_NONBLOCK);
    }
    uint8_t pkt[48];
    triada_wifi_ntp_build_request(pkt);
    int sent = sendto(sock, pkt, sizeof(pkt), 0, (struct sockaddr*)&dst, sizeof(dst));
    if (sent != (int)sizeof(pkt)) {
        net_err_errno("send", errno);
        ESP_LOGW(TAG, "NTP %s: send failed (%d, errno=%d)", host, sent, errno);
        close(sock);
        return false;
    }
    const int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    bool ok = false;
    uint8_t rx[64];
    while (esp_timer_get_time() < deadline) {
        int n = recvfrom(sock, rx, sizeof(rx), 0, NULL, NULL);
        if (n >= 48) {
            if (triada_wifi_ntp_parse_reply(rx, (size_t)n, out_epoch, out_us)) {
                ok = true;
                break;
            }
        } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            net_err_errno("recv", errno);
            ESP_LOGW(TAG, "NTP %s: recv failed (errno=%d)", host, errno);
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    close(sock);
    if (!ok) {
        if (s_net_err[0] == '\0') {
            net_err_set("timeout");
        }
        ESP_LOGW(TAG, "NTP %s: no valid reply within %lu ms", host, (unsigned long)timeout_ms);
    }
    return ok;
}

/* Case-insensitive prefix test. */
static bool ci_prefix(const char* s, const char* prefix) {
    while (*prefix) {
        char a = *s++;
        char b = *prefix++;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) {
            return false;
        }
    }
    return true;
}

bool triada_wifi_http_time_query(const char* host, uint16_t port, uint32_t timeout_ms, int64_t* out_epoch) {
    if (host == NULL || out_epoch == NULL) {
        return false;
    }
    net_err_set("");
    if (!triada_wifi_is_connected()) {
        net_err_set("wifi not connected");
        ESP_LOGW(TAG, "HTTP %s: wifi not connected", host);
        return false;
    }
    if (timeout_ms == 0) {
        timeout_ms = 2500;
    }
    struct sockaddr_in dst;
    if (!net_resolve(host, port, SOCK_STREAM, &dst)) {
        net_err_set("resolve failed");
        ESP_LOGW(TAG, "HTTP %s: cannot resolve", host);
        return false;
    }
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) {
        net_err_errno("socket", errno);
        ESP_LOGW(TAG, "HTTP %s: socket failed (errno=%d)", host, errno);
        return false;
    }
    int fl = fcntl(sock, F_GETFL, 0);
    if (fl >= 0) {
        fcntl(sock, F_SETFL, fl | O_NONBLOCK);
    }
    const int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;

    bool connected = false;
    int rc = connect(sock, (struct sockaddr*)&dst, sizeof(dst));
    if (rc == 0) {
        connected = true;
    } else if (errno == EINPROGRESS) {
        while (esp_timer_get_time() < deadline) {
            int64_t rem_us = deadline - esp_timer_get_time();
            if (rem_us <= 0) {
                break;
            }
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(sock, &wfds);
            struct timeval tv;
            tv.tv_sec = (time_t)(rem_us / 1000000);
            tv.tv_usec = (suseconds_t)(rem_us % 1000000);
            int sel = select(sock + 1, NULL, &wfds, NULL, &tv);
            if (sel > 0) {
                int soerr = 0;
                socklen_t sl = sizeof(soerr);
                if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &soerr, &sl) == 0 && soerr == 0) {
                    connected = true;
                }
                break;
            }
            if (sel < 0 && errno != EINTR) {
                break;
            }
        }
    }
    if (!connected) {
        net_err_errno("connect", errno);
        ESP_LOGW(TAG, "HTTP %s:%u: connect failed (errno=%d)", host, (unsigned)port, errno);
        close(sock);
        return false;
    }

    char req[128];
    int rl = snprintf(req, sizeof(req),
                      "GET / HTTP/1.0\r\nHost: %s\r\nUser-Agent: TriadaOS\r\nConnection: close\r\n\r\n",
                      host);
    if (rl <= 0 || rl >= (int)sizeof(req)) {
        close(sock);
        return false;
    }
    int off = 0;
    while (off < rl && esp_timer_get_time() < deadline) {
        int n = send(sock, req + off, (size_t)(rl - off), 0);
        if (n > 0) {
            off += n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        break;
    }
    if (off != rl) {
        net_err_errno("send", errno);
        ESP_LOGW(TAG, "HTTP %s: send failed (errno=%d)", host, errno);
        close(sock);
        return false;
    }

    bool ok = false;
    char buf[768];
    size_t len = 0;
    buf[0] = '\0';
    while (len + 1 < sizeof(buf) && esp_timer_get_time() < deadline) {
        int64_t rem_us = deadline - esp_timer_get_time();
        if (rem_us <= 0) {
            break;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sock, &rfds);
        struct timeval tv;
        tv.tv_sec = (time_t)(rem_us / 1000000);
        tv.tv_usec = (suseconds_t)(rem_us % 1000000);
        int sel = select(sock + 1, &rfds, NULL, NULL, &tv);
        if (sel <= 0) {
            if (sel < 0 && errno == EINTR) {
                continue;
            }
            break;
        }
        int n = recv(sock, buf + len, sizeof(buf) - 1 - len, 0);
        if (n > 0) {
            len += (size_t)n;
            buf[len] = '\0';
            if (strstr(buf, "\r\n\r\n") != NULL) {
                break;
            }
        } else if (n == 0) {
            break;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            break;
        }
    }
    close(sock);
    buf[len] = '\0';

    /* Find the "Date:" header (the status line cannot start with "Date:"
     * because it begins with "HTTP/"). Also accept a leading Date line. */
    const char* line = buf;
    while (line != NULL && *line != '\0') {
        const char* next = strstr(line, "\r\n");
        if (ci_prefix(line, "date:")) {
            const char* val = line + 5;
            while (*val == ' ' || *val == '\t') {
                val++;
            }
            if (triada_wifi_http_date_parse(val, out_epoch)) {
                ok = true;
            }
            break;
        }
        if (next == NULL) {
            break;
        }
        line = next + 2;
        if (next[2] == '\r' && next[3] == '\n') {
            break; /* end of headers */
        }
    }
    if (!ok) {
        if (s_net_err[0] == '\0') {
            net_err_set(len > 0 ? "no Date header" : "timeout");
        }
        ESP_LOGW(TAG, "HTTP %s: no valid Date header within %lu ms", host, (unsigned long)timeout_ms);
    }
    return ok;
}

bool triada_wifi_set_epoch(int64_t epoch, uint32_t usec) {
    if (epoch <= (int64_t)1577836800LL) {
        return false;
    }
    struct timeval tv;
    tv.tv_sec = (time_t)epoch;
    tv.tv_usec = (suseconds_t)(usec % 1000000u);
    if (settimeofday(&tv, NULL) != 0) {
        ESP_LOGW(TAG, "settimeofday failed (errno=%d)", errno);
        return false;
    }
    time_t now = time(NULL);
    const bool sane = now > (time_t)1577836800;
    struct tm tmv;
    gmtime_r(&now, &tmv);
    ESP_LOGI(TAG, "clock set: %04d-%02d-%02d %02d:%02d:%02d UTC (epoch %ld)", tmv.tm_year + 1900,
             tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec, (long)now);
    return sane;
}

bool triada_wifi_sntp_sync(uint32_t timeout_ms) {
    if (!triada_wifi_is_connected()) {
        ESP_LOGW(TAG, "SNTP: wifi not connected");
        return false;
    }
    if (timeout_ms == 0) {
        timeout_ms = TRIADA_WIFI_SNTP_TIMEOUT_DEFAULT_MS;
    }
    /* Keep the radio out of modem sleep while waiting for UDP replies. */
    esp_wifi_set_ps(WIFI_PS_NONE);
    char link[128];
    if (triada_wifi_describe_link(link, sizeof(link))) {
        ESP_LOGI(TAG, "SNTP: link %s", link);
    }

    /* Numeric first (no DNS needed), then pool.ntp.org via DNS. */
    static const char* const ntp_servers[] = {
        "162.159.200.1", /* time.cloudflare.com */
        "216.239.35.0",  /* time.google.com */
        "129.6.15.28",   /* time-a-g.nist.gov */
        TRIADA_WIFI_SNTP_SERVER,
    };
    uint32_t ntp_per = (timeout_ms * 6u / 10u) / 4u;
    if (ntp_per < 800u) ntp_per = 800u;
    if (ntp_per > 1500u) ntp_per = 1500u;
    for (size_t i = 0; i < sizeof(ntp_servers) / sizeof(ntp_servers[0]); i++) {
        int64_t epoch = 0;
        uint32_t us = 0;
        if (triada_wifi_ntp_query(ntp_servers[i], ntp_per, &epoch, &us)) {
            ESP_LOGI(TAG, "SNTP: %s replied (epoch %ld)", ntp_servers[i], (long)epoch);
            return triada_wifi_set_epoch(epoch, us);
        }
    }

    /* UDP/123 filtered? Fall back to the Date header of a plain HTTP reply. */
    static const char* const http_hosts[] = {"1.1.1.1", "1.0.0.1"};
    uint32_t http_per = (timeout_ms * 4u / 10u) / 2u;
    if (http_per < 1200u) http_per = 1200u;
    if (http_per > 3000u) http_per = 3000u;
    for (size_t i = 0; i < sizeof(http_hosts) / sizeof(http_hosts[0]); i++) {
        int64_t epoch = 0;
        if (triada_wifi_http_time_query(http_hosts[i], 80, http_per, &epoch)) {
            ESP_LOGI(TAG, "HTTP time: %s replied (epoch %ld)", http_hosts[i], (long)epoch);
            return triada_wifi_set_epoch(epoch, 0);
        }
    }
    ESP_LOGW(TAG, "SNTP failed: no NTP or HTTP time source answered");
    return false;
}

/* ------------------------------------------------------------------ */
/* Scan                                                                */
/* ------------------------------------------------------------------ */

/* Scan buffer cap: WiFi-visible AP count is realistically below this, and
 * it bounds the heap block (sizeof(wifi_ap_record_t) is ~90 bytes). */
#define SCAN_RECORDS_MAX 50

/* Run a blocking all-channel scan and copy up to max_records raw driver
 * records into records[]. Returns the record count or -1. */
static int scan_collect(wifi_ap_record_t* records, uint16_t max_records) {
    if (!records || max_records == 0) {
        return -1;
    }
    if (!ensure_started()) {
        return -1;
    }
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_TIMEOUT_MS)) != pdTRUE) {
        return -1;
    }

    const wifi_scan_config_t scan_cfg = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0, /* all channels */
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    esp_err_t err = esp_wifi_scan_start(&scan_cfg, true); /* blocks ~2 s */
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "scan start: %s", esp_err_to_name(err));
        xSemaphoreGive(s_lock);
        return -1;
    }

    uint16_t found = 0;
    esp_wifi_scan_get_ap_num(&found);
    uint16_t want = (found > max_records) ? max_records : found;
    uint16_t got = 0;
    if (want > 0) {
        got = want;
        if (esp_wifi_scan_get_ap_records(&got, records) != ESP_OK) {
            got = 0;
        }
    }
    esp_wifi_clear_ap_list(); /* release entries we did not consume */
    xSemaphoreGive(s_lock);
    return (int)got;
}

static void copy_ssid(const uint8_t src[TRIADA_WIFI_SSID_MAX_LEN], char dst[TRIADA_WIFI_SSID_MAX_LEN + 1]) {
    memcpy(dst, src, TRIADA_WIFI_SSID_MAX_LEN);
    dst[TRIADA_WIFI_SSID_MAX_LEN] = '\0';
}

static void record_to_ap(const wifi_ap_record_t* rec, triada_wifi_ap_t* ap) {
    copy_ssid(rec->ssid, ap->ssid);
    ap->rssi = rec->rssi;
    ap->channel = rec->primary;
    ap->authmode = (uint8_t)rec->authmode;
}

/* Sort by RSSI descending. Works for both triada_wifi_ap_t and
 * triada_wifi_ap_ext_t arrays: `ap` is the first member of the ext struct,
 * so the element pointers alias its embedded triada_wifi_ap_t. */
static int ap_cmp_rssi(const void* a, const void* b) {
    const triada_wifi_ap_t* x = (const triada_wifi_ap_t*)a;
    const triada_wifi_ap_t* y = (const triada_wifi_ap_t*)b;
    if (x->rssi != y->rssi) {
        return (int)y->rssi - (int)x->rssi; /* strongest first */
    }
    return (int)x->channel - (int)y->channel; /* deterministic ties */
}

int triada_wifi_scan(triada_wifi_ap_t* out, size_t max) {
    if (!out || max == 0) {
        return -1;
    }
    if (max > (size_t)SCAN_RECORDS_MAX) {
        max = SCAN_RECORDS_MAX;
    }
    wifi_ap_record_t* records = malloc(max * sizeof(wifi_ap_record_t));
    if (!records) {
        return -1;
    }
    const int count = scan_collect(records, (uint16_t)max);
    int result = -1;
    if (count >= 0) {
        for (int i = 0; i < count; i++) {
            record_to_ap(&records[i], &out[i]);
        }
        qsort(out, (size_t)count, sizeof(triada_wifi_ap_t), ap_cmp_rssi);
        result = count;
    }
    free(records);
    return result;
}

int triada_wifi_scan_ex(triada_wifi_ap_ext_t* out, size_t max) {
    if (!out || max == 0) {
        return -1;
    }
    if (max > (size_t)SCAN_RECORDS_MAX) {
        max = SCAN_RECORDS_MAX;
    }
    wifi_ap_record_t* records = malloc(max * sizeof(wifi_ap_record_t));
    if (!records) {
        return -1;
    }
    const int count = scan_collect(records, (uint16_t)max);
    int result = -1;
    if (count >= 0) {
        for (int i = 0; i < count; i++) {
            record_to_ap(&records[i], &out[i].ap);
            memcpy(out[i].bssid, records[i].bssid, TRIADA_WIFI_MAC_LEN);
        }
        qsort(out, (size_t)count, sizeof(triada_wifi_ap_ext_t), ap_cmp_rssi);
        result = count;
    }
    free(records);
    return result;
}

/* Fresh scan + BSSID lookup, used to resolve the target AP channel.
 * Returns true and sets *channel_out when the BSSID was seen. */
static bool find_ap_channel(const uint8_t bssid[TRIADA_WIFI_MAC_LEN], uint8_t* channel_out) {
    if (!bssid || !channel_out) {
        return false;
    }
    wifi_ap_record_t* records = malloc(SCAN_RECORDS_MAX * sizeof(wifi_ap_record_t));
    if (!records) {
        return false;
    }
    bool found = false;
    const int count = scan_collect(records, (uint16_t)SCAN_RECORDS_MAX);
    for (int i = 0; i < count; i++) {
        if (memcmp(records[i].bssid, bssid, TRIADA_WIFI_MAC_LEN) == 0) {
            *channel_out = records[i].primary;
            found = true;
            break;
        }
    }
    free(records);
    return found;
}

/* ------------------------------------------------------------------ */
/* Promiscuous client discovery                                        */
/* ------------------------------------------------------------------ */

static void track_client(const uint8_t mac[TRIADA_WIFI_MAC_LEN]) {
    for (int i = 0; i < s_clients.list_count; i++) {
        if (triada_wifi_mac_equal(mac, s_clients.list[i])) {
            return;
        }
    }
    if (s_clients.list_count >= CLIENT_TRACKED_MAX) {
        return;
    }
    memcpy(s_clients.list[s_clients.list_count], mac, TRIADA_WIFI_MAC_LEN);
    s_clients.list_count++;
}

/* Promiscuous RX callback (WiFi task context): classify data frames and
 * enqueue the associated STA MAC for the capturing task. */
static void rx_cb(void* buf, wifi_promiscuous_pkt_type_t type) {
    if (type != WIFI_PKT_DATA) {
        return;
    }
    const wifi_promiscuous_pkt_t* pkt = (const wifi_promiscuous_pkt_t*)buf;
    if (!pkt) {
        return;
    }
    const size_t len = (size_t)pkt->rx_ctrl.sig_len;
    if (len < 24) {
        return;
    }

    triada_wifi_frame_info_t info;
    if (!triada_wifi_parse_frame(pkt->payload, len, &info)) {
        return;
    }
    uint8_t sta[TRIADA_WIFI_MAC_LEN];
    uint8_t bss[TRIADA_WIFI_MAC_LEN];
    if (!triada_wifi_frame_station(&info, sta, bss)) {
        return;
    }
    if (s_clients.filter_active && !triada_wifi_mac_equal(bss, s_clients.target_bssid)) {
        return;
    }

    const uint32_t next = (s_clients.ring_wr + 1) % CLIENT_RING_SIZE;
    if (next == s_clients.ring_rd) {
        return; /* ring full: drop, the listener keeps up in practice */
    }
    memcpy(s_clients.ring[s_clients.ring_wr].mac, sta, TRIADA_WIFI_MAC_LEN);
    s_clients.ring[s_clients.ring_wr].rssi = pkt->rx_ctrl.rssi;
    s_clients.ring_wr = next;
}

int triada_wifi_ap_clients(const uint8_t bssid[TRIADA_WIFI_MAC_LEN],
                           uint8_t (*clients)[TRIADA_WIFI_MAC_LEN],
                           size_t max_clients,
                           uint32_t listen_ms) {
    if (!bssid || !clients || max_clients == 0) {
        return -1;
    }
    if (triada_wifi_mac_equal(bssid, triada_wifi_mac_broadcast)) {
        return -1; /* a concrete target AP is required */
    }
    if (!ensure_started()) {
        return -1;
    }

    uint8_t channel = 0;
    if (!find_ap_channel(bssid, &channel)) {
        ESP_LOGW(TAG, "ap clients: target bssid not in scan results");
        return -1;
    }

    /* Promiscuous monitoring needs a free radio: leave any association. */
    triada_wifi_disconnect();
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_TIMEOUT_MS)) != pdTRUE) {
        return -1;
    }

    memset((void*)&s_clients, 0, sizeof(s_clients));
    memcpy(s_clients.target_bssid, bssid, TRIADA_WIFI_MAC_LEN);
    s_clients.filter_active = true;

    const wifi_promiscuous_filter_t data_only = {.filter_mask = WIFI_PROMIS_FILTER_MASK_DATA};
    esp_wifi_set_promiscuous_filter(&data_only);
    esp_wifi_set_promiscuous_rx_cb(rx_cb);
    esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
    esp_wifi_set_promiscuous(true);
    xSemaphoreGive(s_lock);

    const TickType_t start = xTaskGetTickCount();
    const TickType_t budget = pdMS_TO_TICKS(listen_ms);
    do {
        while (s_clients.ring_rd != s_clients.ring_wr) {
            const client_evt_t ev = s_clients.ring[s_clients.ring_rd];
            s_clients.ring_rd = (s_clients.ring_rd + 1) % CLIENT_RING_SIZE;
            track_client(ev.mac);
        }
        vTaskDelay(pdMS_TO_TICKS(CLIENT_POLL_MS));
    } while ((xTaskGetTickCount() - start) < budget);

    /* Restore the radio: promiscuous off, callback detached, default filter. */
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_TIMEOUT_MS)) == pdTRUE) {
        esp_wifi_set_promiscuous(false);
        esp_wifi_set_promiscuous_rx_cb(NULL);
        const wifi_promiscuous_filter_t all = {
            .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_CTRL |
                           WIFI_PROMIS_FILTER_MASK_DATA,
        };
        esp_wifi_set_promiscuous_filter(&all);
        xSemaphoreGive(s_lock);
    }

    const int count = s_clients.list_count;
    const int written = (count > (int)max_clients) ? (int)max_clients : count;
    for (int i = 0; i < written; i++) {
        memcpy(clients[i], s_clients.list[i], TRIADA_WIFI_MAC_LEN);
    }
    ESP_LOGI(TAG, "ap clients: %u found on ch %u", (unsigned)count, (unsigned)channel);
    return count;
}

/* ------------------------------------------------------------------ */
/* Deauthentication                                                    */
/* ------------------------------------------------------------------ */

int triada_wifi_deauth(const uint8_t bssid[TRIADA_WIFI_MAC_LEN],
                       const uint8_t* clients,
                       size_t count,
                       uint32_t burst_ms) {
    if (!bssid) {
        return -1;
    }
    if (!ensure_started()) {
        return -1;
    }
    uint8_t channel = 0;
    if (!find_ap_channel(bssid, &channel)) {
        ESP_LOGW(TAG, "deauth: target bssid not in scan results");
        return -1;
    }
    return triada_wifi_deauth_ex(bssid, channel, clients, count, burst_ms);
}

int triada_wifi_deauth_ex(const uint8_t bssid[TRIADA_WIFI_MAC_LEN],
                          uint8_t channel,
                          const uint8_t* clients,
                          size_t count,
                          uint32_t burst_ms) {
    if (!bssid || channel < 1 || channel > 14) {
        return -1;
    }
    if (!ensure_started()) {
        return -1;
    }

    /* Raw TX on a foreign channel cannot share the radio with a connected
     * STA: leave any association first. */
    triada_wifi_disconnect();
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_TIMEOUT_MS)) != pdTRUE) {
        return -1;
    }
    esp_wifi_set_promiscuous_rx_cb(NULL);
    /* esp_wifi_80211_tx is accepted on a started STA interface; enabling
     * promiscuous mode keeps the radio parked on the chosen channel for the
     * burst (standard practice, see component README). */
    esp_wifi_set_promiscuous(true);
    esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
    xSemaphoreGive(s_lock);

    const bool broadcast = (!clients || count == 0);
    uint8_t frame[TRIADA_WIFI_DEAUTH_FRAME_LEN];
    uint32_t sent = 0;
    const TickType_t start = xTaskGetTickCount();
    const TickType_t budget = pdMS_TO_TICKS(burst_ms);

    do {
        const size_t targets = broadcast ? 1 : count;
        for (size_t i = 0; i < targets; i++) {
            const uint8_t* dest =
                broadcast ? triada_wifi_mac_broadcast : &clients[i * TRIADA_WIFI_MAC_LEN];
            triada_wifi_build_deauth_frame(frame, dest, bssid, TRIADA_WIFI_DEAUTH_REASON);

            esp_err_t err = esp_wifi_80211_tx(WIFI_IF_STA, frame, TRIADA_WIFI_DEAUTH_FRAME_LEN, true);
            for (int retry = 0; err == ESP_ERR_NO_MEM && retry < DEAUTH_TX_RETRY; retry++) {
                vTaskDelay(1); /* let the driver TX ring drain, then retry */
                err = esp_wifi_80211_tx(WIFI_IF_STA, frame, TRIADA_WIFI_DEAUTH_FRAME_LEN, true);
            }
            if (err == ESP_OK) {
                sent++;
            } else {
                ESP_LOGD(TAG, "80211_tx: %s", esp_err_to_name(err));
            }
            vTaskDelay(pdMS_TO_TICKS(TRIADA_WIFI_DEAUTH_TX_PERIOD_MS));
        }
    } while ((xTaskGetTickCount() - start) < budget);

    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_TIMEOUT_MS)) == pdTRUE) {
        esp_wifi_set_promiscuous(false);
        esp_wifi_set_promiscuous_rx_cb(NULL);
        xSemaphoreGive(s_lock);
    }
    ESP_LOGI(TAG, "deauth: %lu frames sent (bssid ch %u)", (unsigned long)sent, (unsigned)channel);
    return (int)sent;
}

/* ------------------------------------------------------------------ */
/* Local setup hotspot: open SoftAP + phone time page + DNS catch-all   */
/* ------------------------------------------------------------------ */

/* Served for every path except /set. Phones show this page automatically
 * (captive portal) and the script immediately submits the phone's clock. */
static const char k_ap_page[] =
    "<!doctype html><html><head><meta charset=utf-8>"
    "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
    "<title>TriadaOS time</title></head>"
    "<body style=\"font-family:sans-serif;text-align:center;padding:20px\">"
    "<h2>TriadaOS</h2><p id=s>Sending phone time...</p>"
    "<p><button onclick=\"send()\" style=\"padding:10px 18px;font-size:16px\">"
    "Sync time again</button></p>"
    "<script>const s=document.getElementById('s');"
    "function send(){const t=Math.floor(Date.now()/1000);"
    "fetch('/set?t='+t).then(r=>r.text()).then(x=>{"
    "s.textContent='Device time set to '+new Date(t*1000).toLocaleString()+' ('+x+')';"
    "}).catch(e=>{s.textContent='Retry: '+e;});}send();</script></body></html>";

static esp_netif_t* s_netif_ap;
static bool s_ap_running;
static int s_ap_http_fd = -1;
static int s_ap_dns_fd = -1;
static uint8_t s_ap_ip[4] = {192, 168, 4, 1};
static char s_ap_status[48] = "waiting for phone";

const char* triada_wifi_ap_status(void) {
    return s_ap_status;
}

bool triada_wifi_ap_running(void) {
    return s_ap_running;
}

static void ap_set_status(const char* s) {
    snprintf(s_ap_status, sizeof(s_ap_status), "%s", s ? s : "");
}

static bool ap_send_all(int fd, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    while (len > 0) {
        int n = send(fd, p, len, 0);
        if (n <= 0) {
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

bool triada_wifi_ap_start(const char* ssid) {
    if (!ssid || ssid[0] == '\0') {
        return false;
    }
    const size_t ssid_len = strnlen(ssid, TRIADA_WIFI_SSID_MAX_LEN + 1);
    if (ssid_len > TRIADA_WIFI_SSID_MAX_LEN) {
        return false;
    }
    if (s_ap_running) {
        return true;
    }
    if (!ensure_started()) {
        return false;
    }
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_TIMEOUT_MS)) != pdTRUE) {
        return false;
    }

    bool ok = false;
    disconnect_locked();
    vTaskDelay(pdMS_TO_TICKS(50));

    if (!s_netif_ap) {
        s_netif_ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
        if (!s_netif_ap) {
            s_netif_ap = esp_netif_create_default_wifi_ap();
        }
    }
    if (!s_netif_ap) {
        ESP_LOGE(TAG, "setup AP: cannot create AP netif");
        goto done;
    }

    wifi_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    memcpy(cfg.ap.ssid, ssid, ssid_len);
    cfg.ap.ssid_len = (uint8_t)ssid_len;
    cfg.ap.channel = 6;
    cfg.ap.authmode = WIFI_AUTH_OPEN;
    cfg.ap.max_connection = 4;
    cfg.ap.pmf_cfg.required = false;

    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_AP, &cfg);
    }
    if (err == ESP_OK) {
        err = esp_wifi_start();
        if (err == ESP_ERR_WIFI_STATE) {
            err = ESP_OK; /* already started */
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "setup AP start: %s", esp_err_to_name(err));
        esp_wifi_set_mode(WIFI_MODE_STA);
        goto done;
    }

    /* DHCP hands out the AP address as DNS so phone captive-portal probes
     * (which resolve arbitrary names) land on our page. */
    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(s_netif_ap, &ip) == ESP_OK && ip.ip.addr != 0) {
        uint32_t a = ip.ip.addr;
        memcpy(s_ap_ip, &a, 4);
    }
    esp_netif_dns_info_t dns;
    memset(&dns, 0, sizeof(dns));
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    memcpy(&dns.ip.u_addr.ip4.addr, s_ap_ip, 4);
    esp_netif_dhcps_stop(s_netif_ap);
    esp_netif_dhcps_option(
        s_netif_ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &dns, sizeof(dns));
    esp_netif_dhcps_start(s_netif_ap);

    int dns_fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    int http_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    bool sock_ok = (dns_fd >= 0 && http_fd >= 0);
    if (sock_ok) {
        int fl = fcntl(dns_fd, F_GETFL, 0);
        fcntl(dns_fd, F_SETFL, fl | O_NONBLOCK);
        fl = fcntl(http_fd, F_GETFL, 0);
        fcntl(http_fd, F_SETFL, fl | O_NONBLOCK);
        int one = 1;
        setsockopt(http_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(53);
        if (bind(dns_fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
            sock_ok = false;
        }
        addr.sin_port = htons(80);
        if (sock_ok && bind(http_fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
            sock_ok = false;
        }
        if (sock_ok && listen(http_fd, 4) != 0) {
            sock_ok = false;
        }
    }
    if (!sock_ok) {
        ESP_LOGE(TAG, "setup AP: socket setup failed");
        if (dns_fd >= 0) close(dns_fd);
        if (http_fd >= 0) close(http_fd);
        esp_wifi_set_mode(WIFI_MODE_STA);
        goto done;
    }
    s_ap_dns_fd = dns_fd;
    s_ap_http_fd = http_fd;
    s_ap_running = true;
    ap_set_status("waiting for phone");
    ESP_LOGI(TAG, "setup AP '%s' up: http://%u.%u.%u.%u/", ssid, s_ap_ip[0], s_ap_ip[1], s_ap_ip[2],
             s_ap_ip[3]);
    ok = true;

done:
    xSemaphoreGive(s_lock);
    return ok;
}

void triada_wifi_ap_stop(void) {
    if (s_ap_dns_fd >= 0) {
        close(s_ap_dns_fd);
        s_ap_dns_fd = -1;
    }
    if (s_ap_http_fd >= 0) {
        close(s_ap_http_fd);
        s_ap_http_fd = -1;
    }
    if (!s_ap_running) {
        return;
    }
    if (s_lock && xSemaphoreTake(s_lock, pdMS_TO_TICKS(LOCK_TIMEOUT_MS)) == pdTRUE) {
        esp_wifi_set_mode(WIFI_MODE_STA);
        s_sta_connected = false;
        s_got_ip = false;
        xSemaphoreGive(s_lock);
    }
    s_ap_running = false;
    ap_set_status("stopped");
    ESP_LOGI(TAG, "setup AP stopped");
}

bool triada_wifi_ap_poll(int64_t* out_epoch) {
    if (!s_ap_running) {
        return false;
    }
    /* DNS catch-all: answer up to 8 pending queries. */
    if (s_ap_dns_fd >= 0) {
        for (int i = 0; i < 8; i++) {
            uint8_t q[256];
            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            int n = recvfrom(s_ap_dns_fd, q, sizeof(q), 0, (struct sockaddr*)&from, &fl);
            if (n <= 0) {
                break;
            }
            uint8_t resp[384];
            size_t r = triada_wifi_dns_reply(q, (size_t)n, s_ap_ip, resp, sizeof(resp));
            if (r > 0) {
                sendto(s_ap_dns_fd, resp, r, 0, (struct sockaddr*)&from, fl);
            }
        }
    }
    bool applied = false;
    /* HTTP: handle up to 2 connections per pump. */
    if (s_ap_http_fd >= 0) {
        for (int k = 0; k < 2; k++) {
            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            int c = accept(s_ap_http_fd, (struct sockaddr*)&from, &fl);
            if (c < 0) {
                break;
            }
            struct timeval tv;
            tv.tv_sec = 0;
            tv.tv_usec = 400000;
            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            char req[1024];
            size_t got = 0;
            while (got + 1 < sizeof(req)) {
                int n = recv(c, req + got, sizeof(req) - 1 - got, 0);
                if (n <= 0) {
                    break;
                }
                got += (size_t)n;
                req[got] = '\0';
                if (strstr(req, "\r\n\r\n") || strstr(req, "\n\n")) {
                    break;
                }
            }
            if (got > 0) {
                req[got] = '\0';
                char method[8] = {0};
                char target[192] = {0};
                if (sscanf(req, "%7s %191s", method, target) == 2) {
                    if (strncmp(target, "/set", 4) == 0) {
                        int64_t epoch = 0;
                        char body[48];
                        int bl;
                        bool ok = triada_wifi_http_query_time(target, &epoch) &&
                                  triada_wifi_set_epoch(epoch, 0);
                        if (ok) {
                            applied = true;
                            if (out_epoch) {
                                *out_epoch = epoch;
                            }
                            ap_set_status("time set from phone");
                            ESP_LOGI(TAG, "phone time applied: %ld", (long)epoch);
                            bl = snprintf(body, sizeof(body), "ok %ld", (long)epoch);
                        } else {
                            ap_set_status("time set failed");
                            bl = snprintf(body, sizeof(body), "bad time");
                        }
                        if (bl < 0) {
                            bl = 0;
                        }
                        char hdr[256];
                        int hl = snprintf(hdr, sizeof(hdr),
                                          "HTTP/1.1 %s\r\nContent-Type: text/plain\r\n"
                                          "Cache-Control: no-store\r\nConnection: close\r\n"
                                          "Content-Length: %d\r\n\r\n%s",
                                          ok ? "200 OK" : "400 Bad Request", bl, body);
                        if (hl > 0) {
                            ap_send_all(c, hdr, (size_t)hl);
                        }
                    } else {
                        /* Any other GET (page, favicon, captive-portal probe)
                         * returns the page so the phone opens it automatically. */
                        ap_set_status("phone opened page");
                        char hdr[224];
                        int hl = snprintf(hdr, sizeof(hdr),
                                          "HTTP/1.1 200 OK\r\n"
                                          "Content-Type: text/html; charset=utf-8\r\n"
                                          "Cache-Control: no-store\r\nConnection: close\r\n"
                                          "Content-Length: %u\r\n\r\n",
                                          (unsigned)strlen(k_ap_page));
                        if (hl > 0) {
                            ap_send_all(c, hdr, (size_t)hl);
                            ap_send_all(c, k_ap_page, strlen(k_ap_page));
                        }
                    }
                }
            }
            close(c);
        }
    }
    return applied;
}
