/* WiFi app: SNTP time sync (credentials from /ext/triadaos/wifi.txt on SD),
 * network scan and deauthentication (AP picker -> passive client capture ->
 * confirm -> reason-7 burst). */

#include "apps_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "triada_board.h"
#include "triada_wifi.h"

#define WIFI_MAX_APS 32
#define WIFI_MAX_CLIENTS 24

/* ------------------------------------------------------------------------- */
/* Shared helpers                                                            */
/* ------------------------------------------------------------------------- */

static bool wifi_load_creds(char* ssid, size_t scap, char* pass, size_t pcap) {
    FILE* f = fopen(TRIADA_WIFI_CREDS_PATH, "r");
    if(!f) return false;
    char buf[320];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    return triada_wifi_parse_creds(buf, ssid, scap, pass, pcap);
}

static bool wifi_creds_present(void) {
    FILE* f = fopen(TRIADA_WIFI_CREDS_PATH, "r");
    if(!f) return false;
    fclose(f);
    return true;
}

/* Persist credentials that just worked (network picked in Scan networks). */
static bool wifi_save_creds(const char* ssid, const char* pass) {
    if(!triada_board_sd_present()) return false;
    mkdir(TRIADA_APP_DIR, 0777);
    FILE* f = fopen(TRIADA_WIFI_CREDS_PATH, "w");
    if(!f) return false;
    fprintf(f, "ssid=%s\npassword=%s\n", ssid, pass ? pass : "");
    fclose(f);
    return true;
}

/* Readable name for a WiFi disconnect reason (short enough for the log). */
static const char* wifi_connect_why(uint8_t r) {
    switch(r) {
    case 2:   /* AUTH_EXPIRE */
    case 14:  /* MIC_FAILURE */
    case 15:  /* 4WAY_HANDSHAKE_TIMEOUT */
    case 16:  /* GROUP_KEY_UPDATE_TIMEOUT */
    case 17:  /* IE_IN_4WAY_DIFFERS */
    case 23:  /* 802_1X_AUTH_FAILED */
    case 202: /* AUTH_FAIL */
    case 203: /* ASSOC_FAIL */
    case 204: /* HANDSHAKE_TIMEOUT */
    case 205: /* CONNECTION_FAIL */
        return "Wrong password";
    case 201: /* NO_AP_FOUND */
        return "Network not found";
    default:
        return "Connect failed";
    }
}

static const char* wifi_auth_str(uint8_t auth) {
    switch(auth) {
    case TRIADA_WIFI_AUTH_OPEN:
        return "open";
    case TRIADA_WIFI_AUTH_WEP:
        return "WEP";
    case TRIADA_WIFI_AUTH_WPA_PSK:
        return "WPA";
    case TRIADA_WIFI_AUTH_WPA2_PSK:
        return "WPA2";
    case TRIADA_WIFI_AUTH_WPA_WPA2_PSK:
        return "WPA2";
    case TRIADA_WIFI_AUTH_WPA3_PSK:
        return "WPA3";
    case TRIADA_WIFI_AUTH_WPA2_WPA3_PSK:
        return "WPA3";
    case TRIADA_WIFI_AUTH_ENTERPRISE:
        return "802.1X";
    default:
        return "WPA";
    }
}

static uint16_t rssi_color(const TriadaTheme* th, int8_t rssi) {
    if(rssi > -60) return th->green;
    if(rssi > -75) return th->yellow;
    return th->dim;
}

/* ------------------------------------------------------------------------- */
/* Root menu                                                                 */
/* ------------------------------------------------------------------------- */

enum {
    WIFI_ITEM_SNTP = 0,
    WIFI_ITEM_PHONE_AP,
    WIFI_ITEM_SCAN,
    WIFI_ITEM_DEAUTH,
    WIFI_ITEM_EDIT,
    WIFI_ITEM_FILE,
    WIFI_ITEM_COUNT
};

static TriadaList s_menu_list;

/* ---- on-device wifi.txt editor (keyboard) ---- */

static char s_edit_ssid[33];
static char s_edit_pass[65];

static void wifi_edit_save(TriadaUi* ui, const char* text, void* ctx);
static void wifi_edit_ssid_done(TriadaUi* ui, const char* text, void* ctx) {
    (void)ctx;
    snprintf(s_edit_ssid, sizeof(s_edit_ssid), "%s", text);
    ui_text_input(ui, "WiFi password", s_edit_pass, true, 64, wifi_edit_save, NULL);
}

static void wifi_edit_save(TriadaUi* ui, const char* text, void* ctx) {
    (void)ctx;
    snprintf(s_edit_pass, sizeof(s_edit_pass), "%s", text);
    if(!triada_board_sd_present()) {
        triada_ui_toast(ui, "No SD card");
        return;
    }
    mkdir(TRIADA_APP_DIR, 0777);
    FILE* f = fopen(TRIADA_WIFI_CREDS_PATH, "w");
    if(!f) {
        triada_ui_toast(ui, "Cannot write SD");
        return;
    }
    fprintf(f, "ssid=%s\npassword=%s\n", s_edit_ssid, s_edit_pass);
    fclose(f);
    triada_ui_toast(ui, "Saved wifi.txt");
}

static void wifi_edit_start(TriadaUi* ui) {
    char ssid[33], pass[65];
    if(!wifi_load_creds(ssid, sizeof(ssid), pass, sizeof(pass))) {
        ssid[0] = '\0';
        pass[0] = '\0';
    }
    snprintf(s_edit_ssid, sizeof(s_edit_ssid), "%s", ssid);
    snprintf(s_edit_pass, sizeof(s_edit_pass), "%s", pass);
    ui_text_input(ui, "WiFi network (SSID)", s_edit_ssid, false, 32, wifi_edit_ssid_done, NULL);
}

static TriadaScreen* wifi_scan_screen(void);
static TriadaScreen* wifi_deauth_screen(void);
static TriadaScreen* wifi_sync_screen(void);
static TriadaScreen* wifi_phone_screen(void);


static bool wifi_menu_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_menu_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_menu_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        switch((int)s_menu_list.sel) {
        case WIFI_ITEM_SNTP:
            ui_push(ui, wifi_sync_screen(), +1);
            return true;
        case WIFI_ITEM_PHONE_AP:
            ui_push(ui, wifi_phone_screen(), +1);
            return true;
        case WIFI_ITEM_SCAN:
            ui_push(ui, wifi_scan_screen(), +1);
            return true;
        case WIFI_ITEM_DEAUTH:
            ui_push(ui, wifi_deauth_screen(), +1);
            return true;
        case WIFI_ITEM_EDIT:
            wifi_edit_start(ui);
            return true;
        case WIFI_ITEM_FILE:
            triada_ui_toast(ui, wifi_creds_present() ? "wifi.txt found on SD" : "wifi.txt missing on SD");
            return true;
        default:
            return true;
        }
    }
    return false;
}

static void wifi_menu_row(
    void* ctx,
    int index,
    bool selected,
    char* label,
    size_t label_cap,
    char* value,
    size_t value_cap,
    uint16_t* value_color) {
    TriadaUi* ui = (TriadaUi*)ctx;
    (void)selected;
    switch(index) {
    case WIFI_ITEM_SNTP:
        snprintf(label, label_cap, "Sync time (SNTP)");
        value[0] = '\0';
        break;
    case WIFI_ITEM_PHONE_AP:
        snprintf(label, label_cap, "Phone time hotspot");
        snprintf(value, value_cap, "WiFi AP");
        *value_color = ui->th->accent_hi;
        break;
    case WIFI_ITEM_SCAN:
        snprintf(label, label_cap, "Scan networks");
        value[0] = '\0';
        break;
    case WIFI_ITEM_DEAUTH:
        snprintf(label, label_cap, "Deauth attack");
        value[0] = '\0';
        break;
    case WIFI_ITEM_EDIT:
        snprintf(label, label_cap, "Edit credentials");
        value[0] = '\0';
        break;
    case WIFI_ITEM_FILE:
        snprintf(label, label_cap, "wifi.txt on SD");
        if(wifi_creds_present()) {
            snprintf(value, value_cap, "found");
            *value_color = ui->th->green;
        } else {
            snprintf(value, value_cap, "missing");
            *value_color = ui->th->yellow;
        }
        break;
    default:
        label[0] = '\0';
        break;
    }
}

static void wifi_menu_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    ui_list_init(&s_menu_list, WIFI_ITEM_COUNT, apps_rows(ui));
}

static void wifi_menu_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_menu_list, wifi_menu_row, ui);
}

static const TriadaScreenOps k_wifi_menu_ops = {
    .name = "wifi-menu",
    .enter = wifi_menu_enter,
    .input = wifi_menu_input,
    .draw = wifi_menu_draw,
};

static TriadaScreen k_wifi_menu = {
    .ops = &k_wifi_menu_ops,
    .title = "WiFi",
    .hints = "UP/DW move   SEL open   hold UP back",
};

/* ------------------------------------------------------------------------- */
/* Time sync screen: one blocking network step per tick, live log lines      */
/* ------------------------------------------------------------------------- */

#define WIFI_SYNC_LOG_MAX 12
#define WIFI_SYNC_LOG_LINES 9
#define WIFI_SYNC_LOG_LEN 66
#define WIFI_SYNC_NTP_COUNT 4
#define WIFI_SYNC_HTTP_COUNT 2
#define SYNC_STEP_CONNECT 0
#define SYNC_STEP_SETTLE 1
#define SYNC_STEP_NTP_FIRST 2
#define SYNC_STEP_HTTP_FIRST (SYNC_STEP_NTP_FIRST + WIFI_SYNC_NTP_COUNT)
#define SYNC_STEP_DONE (SYNC_STEP_HTTP_FIRST + WIFI_SYNC_HTTP_COUNT)

static const char* const k_sync_ntp_hosts[WIFI_SYNC_NTP_COUNT] = {
    "162.159.200.1", "216.239.35.0", "129.6.15.28", "pool.ntp.org"};
static const char* const k_sync_http_hosts[WIFI_SYNC_HTTP_COUNT] = {"1.1.1.1", "1.0.0.1"};

/* Network picked in Scan networks: consumed by the next wifi_sync_enter(). */
static bool s_sync_override;
static char s_sync_override_ssid[33];
static char s_sync_override_pass[65];

static struct {
    char ssid[33];
    char pass[65];
    int step;
    bool ok;
    bool done;
    bool from_scan;
    int log_count;
    char log[WIFI_SYNC_LOG_MAX][WIFI_SYNC_LOG_LEN];
    char status[40];
    bool settle_waiting;
    uint32_t settle_start;
} s_sync;

static void sync_log(const char* fmt, ...) {
    char buf[WIFI_SYNC_LOG_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if(s_sync.log_count < WIFI_SYNC_LOG_MAX) {
        snprintf(s_sync.log[s_sync.log_count], WIFI_SYNC_LOG_LEN, "%s", buf);
        s_sync.log_count++;
        return;
    }
    memmove(s_sync.log[0], s_sync.log[1], sizeof(s_sync.log[0]) * (WIFI_SYNC_LOG_MAX - 1));
    snprintf(s_sync.log[WIFI_SYNC_LOG_MAX - 1], WIFI_SYNC_LOG_LEN, "%s", buf);
}

static void sync_finish(TriadaUi* ui) {
    s_sync.done = true;
    s_sync.step = SYNC_STEP_DONE;
    triada_wifi_disconnect();
    if(s_sync.ok) {
        snprintf(s_sync.status, sizeof(s_sync.status), "Time synced");
        sync_log("Clock updated");
        if(ui) triada_ui_time_changed(ui);
    } else {
        snprintf(s_sync.status, sizeof(s_sync.status), "Sync failed");
        sync_log("No time source: no internet?");
    }
    if(ui) ui->dirty = true;
}

static void wifi_sync_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    memset(&s_sync, 0, sizeof(s_sync));
    bool have = false;
    if(s_sync_override) {
        snprintf(s_sync.ssid, sizeof(s_sync.ssid), "%s", s_sync_override_ssid);
        snprintf(s_sync.pass, sizeof(s_sync.pass), "%s", s_sync_override_pass);
        s_sync.from_scan = true;
        s_sync_override = false; /* one-shot: consumed by this sync run */
        have = true;
    } else {
        char ssid[33], pass[65];
        if(wifi_load_creds(ssid, sizeof(ssid), pass, sizeof(pass))) {
            snprintf(s_sync.ssid, sizeof(s_sync.ssid), "%s", ssid);
            snprintf(s_sync.pass, sizeof(s_sync.pass), "%s", pass);
            have = true;
        }
    }
    if(!have) {
        s_sync.done = true;
        s_sync.step = SYNC_STEP_DONE;
        s_sync.ok = false;
        snprintf(s_sync.status, sizeof(s_sync.status), "No wifi.txt on SD");
        sync_log("Use Scan networks to pick WiFi");
        ui->dirty = true;
        return;
    }
    s_sync.step = SYNC_STEP_CONNECT;
    snprintf(s_sync.status, sizeof(s_sync.status), "Connecting...");
    sync_log("SSID %.28s", s_sync.ssid);
    if(s_sync.pass[0] == '\0') sync_log("(open network, no password)");
    ui->dirty = true;
}

static void wifi_sync_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    if(!s_sync.done) {
        /* Left while a step was still pending: drop the association. */
        s_sync.done = true;
        triada_wifi_disconnect();
    }
}

static bool wifi_sync_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    (void)now_ms;
    if(s_sync.done) return false;

    if(s_sync.step == SYNC_STEP_CONNECT) {
        if(!triada_wifi_connect(s_sync.ssid, s_sync.pass, 15000)) {
            uint8_t r = triada_wifi_last_disconnect_reason();
            const char* why = wifi_connect_why(r);
            sync_log("%s (r=%u)", why, (unsigned)r);
            snprintf(s_sync.status, sizeof(s_sync.status), "%s", why);
            s_sync.ok = false;
            s_sync.done = true;
            s_sync.step = SYNC_STEP_DONE;
            ui->dirty = true;
            return true;
        }
        if(s_sync.from_scan && wifi_save_creds(s_sync.ssid, s_sync.pass)) {
            sync_log("Saved wifi.txt");
        }
        char link[96];
        if(triada_wifi_describe_link(link, sizeof(link))) {
            /* The screen fits ~36 chars: split "ip/gw" and "dns" onto two lines. */
            char* dns = strstr(link, " dns=");
            if(dns) {
                *dns = '\0';
                sync_log("%s", link);
                sync_log("%s", dns + 1);
            } else {
                sync_log("%s", link);
            }
        } else {
            sync_log("Connected (no IP info)");
        }
        snprintf(s_sync.status, sizeof(s_sync.status), "Checking WiFi link...");
        s_sync.step = SYNC_STEP_SETTLE;
        s_sync.settle_waiting = false;
        return true;
    }

    if(s_sync.step == SYNC_STEP_SETTLE) {
        /* Wait ~0.8 s and verify the association survived DHCP: a link that
         * drops right after connect would otherwise fail every probe with
         * "wifi not connected". */
        if(!s_sync.settle_waiting) {
            s_sync.settle_waiting = true;
            s_sync.settle_start = now_ms;
            return true;
        }
        if(!triada_wifi_is_connected()) {
            uint8_t r = triada_wifi_last_disconnect_reason();
            sync_log("WiFi dropped (r=%u)", (unsigned)r);
            snprintf(s_sync.status, sizeof(s_sync.status), "WiFi dropped");
            s_sync.ok = false;
            s_sync.done = true;
            s_sync.step = SYNC_STEP_DONE;
            ui->dirty = true;
            return true;
        }
        if((now_ms - s_sync.settle_start) < 800u) return false;
        snprintf(s_sync.status, sizeof(s_sync.status), "Syncing time...");
        s_sync.step = SYNC_STEP_NTP_FIRST;
        return true;
    }

    if(s_sync.step >= SYNC_STEP_NTP_FIRST && s_sync.step < SYNC_STEP_HTTP_FIRST) {
        const int idx = s_sync.step - SYNC_STEP_NTP_FIRST;
        const char* host = k_sync_ntp_hosts[idx];
        int64_t epoch = 0;
        uint32_t us = 0;
        if(triada_wifi_ntp_query(host, 1200, &epoch, &us)) {
            sync_log("NTP %s ok", host);
            if(triada_wifi_set_epoch(epoch, us)) {
                sync_log("Clock set (UTC)");
                s_sync.ok = true;
            } else {
                sync_log("settimeofday failed");
                s_sync.ok = false;
            }
            sync_finish(ui);
            return true;
        }
        sync_log("NTP %s %.18s", host, triada_wifi_last_net_error());
        s_sync.step++;
        return true;
    }

    if(s_sync.step >= SYNC_STEP_HTTP_FIRST && s_sync.step < SYNC_STEP_DONE) {
        const int idx = s_sync.step - SYNC_STEP_HTTP_FIRST;
        const char* host = k_sync_http_hosts[idx];
        int64_t epoch = 0;
        if(triada_wifi_http_time_query(host, 80, 2500, &epoch)) {
            sync_log("HTTP %s ok", host);
            if(triada_wifi_set_epoch(epoch, 0)) {
                sync_log("Clock set (UTC)");
                s_sync.ok = true;
            } else {
                sync_log("settimeofday failed");
                s_sync.ok = false;
            }
            sync_finish(ui);
            return true;
        }
        sync_log("HTTP %s %.18s", host, triada_wifi_last_net_error());
        s_sync.step++;
        if(s_sync.step >= SYNC_STEP_DONE) {
            s_sync.ok = false;
            sync_finish(ui);
            return true;
        }
        return true;
    }

    s_sync.done = true;
    return false;
}

static bool wifi_sync_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(s_sync.done && key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        ui_pop(ui);
        return true;
    }
    return false;
}

static void wifi_sync_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int x = 10;
    int y = r.y + 3;
    uint16_t scol = s_sync.done ? (s_sync.ok ? th->green : th->red) : th->accent_hi;
    gfx_text(c, x, y, s_sync.status, th->font_text, scol);
    if(!s_sync.done) {
        /* Busy indicator on the right while a step is pending. */
        gfx_text(c, TRIADA_SCREEN_W - x - gfx_text_width("...", th->font_text), y, "...", th->font_text, th->dim);
    }
    gfx_hline(c, x, r.y + 18, TRIADA_SCREEN_W - 2 * x, th->border);
    int ly = r.y + 22;
    int first = s_sync.log_count > WIFI_SYNC_LOG_LINES ? s_sync.log_count - WIFI_SYNC_LOG_LINES : 0;
    for(int i = first; i < s_sync.log_count; i++) {
        const char* line = s_sync.log[i];
        uint16_t col = th->dim;
        if(strstr(line, " ok") != NULL || strcmp(line, "Clock updated") == 0) col = th->green;
        else if(strstr(line, "timeout") != NULL || strstr(line, "err") != NULL ||
                strstr(line, "fail") != NULL || strstr(line, "Wrong") != NULL ||
                strstr(line, "not found") != NULL)
            col = th->yellow;
        gfx_text_clip(c, x, ly, TRIADA_SCREEN_W - 2 * x, line, th->font_text, col);
        ly += 12;
    }
}

static const TriadaScreenOps k_wifi_sync_ops = {
    .name = "wifi-sync",
    .enter = wifi_sync_enter,
    .exit = wifi_sync_exit,
    .input = wifi_sync_input,
    .draw = wifi_sync_draw,
    .tick = wifi_sync_tick,
};

static TriadaScreen k_wifi_sync = {
    .ops = &k_wifi_sync_ops,
    .title = "WiFi time sync",
    .hints = "hold UP back   SEL close when done",
};

static TriadaScreen* wifi_sync_screen(void) {
    return &k_wifi_sync;
}

/* ------------------------------------------------------------------------- */
/* Scan networks                                                             */
/* ------------------------------------------------------------------------- */

static triada_wifi_ap_ext_t s_scan_aps[WIFI_MAX_APS];
static int s_scan_count;
static TriadaList s_scan_list;
static char s_scan_note[48];
static char s_conn_ssid[33];
static char s_conn_pass[65];

/* Enter the time-sync screen for the network chosen in the scan list. */
static void wifi_connect_and_sync(TriadaUi* ui) {
    snprintf(s_sync_override_ssid, sizeof(s_sync_override_ssid), "%s", s_conn_ssid);
    snprintf(s_sync_override_pass, sizeof(s_sync_override_pass), "%s", s_conn_pass);
    s_sync_override = true;
    ui_push(ui, wifi_sync_screen(), +1);
}

static void wifi_scan_pass_done(TriadaUi* ui, const char* text, void* ctx) {
    (void)ctx;
    snprintf(s_conn_pass, sizeof(s_conn_pass), "%s", text);
    wifi_connect_and_sync(ui);
}

static void wifi_scan_connect(TriadaUi* ui) {
    if(s_scan_count <= 0 || s_scan_list.sel < 0 || s_scan_list.sel >= s_scan_count) return;
    const triada_wifi_ap_t* ap = &s_scan_aps[s_scan_list.sel].ap;
    if(ap->ssid[0] == '\0') {
        triada_ui_toast(ui, "Hidden network - use Edit credentials");
        return;
    }
    snprintf(s_conn_ssid, sizeof(s_conn_ssid), "%s", ap->ssid);
    s_conn_pass[0] = '\0';

    /* Open (and Enhanced Open / OWE) networks: connect without any prompt. */
    if(ap->authmode == TRIADA_WIFI_AUTH_OPEN || ap->authmode == TRIADA_WIFI_AUTH_OWE) {
        wifi_connect_and_sync(ui);
        return;
    }

    /* Secured: password keyboard, prefilled when wifi.txt already has this
     * SSID (hold SEL accepts the saved password; CLR + type sets a new one). */
    char saved_ssid[33], saved_pass[65];
    const char* initial = "";
    if(wifi_load_creds(saved_ssid, sizeof(saved_ssid), saved_pass, sizeof(saved_pass)) &&
       strcmp(saved_ssid, ap->ssid) == 0) {
        initial = saved_pass;
    }
    ui_text_input(ui, "WiFi password", initial, true, 64, wifi_scan_pass_done, NULL);
}

static void wifi_scan_reload(TriadaUi* ui) {
    int n = triada_wifi_scan_ex(s_scan_aps, WIFI_MAX_APS);
    if(n < 0) {
        s_scan_count = 0;
        snprintf(s_scan_note, sizeof(s_scan_note), "Scan failed");
    } else {
        s_scan_count = n;
        if(n == 0) snprintf(s_scan_note, sizeof(s_scan_note), "No networks found");
        else s_scan_note[0] = '\0';
    }
    ui_list_init(&s_scan_list, s_scan_count, apps_rows(ui));
    if(ui) ui->dirty = true;
}

static void wifi_scan_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    wifi_scan_reload(ui);
}

static bool wifi_scan_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_scan_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_scan_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        if(s_scan_count == 0) wifi_scan_reload(ui);
        else wifi_scan_connect(ui);
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_LONG) {
        wifi_scan_reload(ui);
        return true;
    }
    return false;
}

static void wifi_scan_row(
    void* ctx,
    int index,
    bool selected,
    char* label,
    size_t label_cap,
    char* value,
    size_t value_cap,
    uint16_t* value_color) {
    TriadaUi* ui = (TriadaUi*)ctx;
    (void)selected;
    if(index < 0 || index >= s_scan_count) return;
    const triada_wifi_ap_t* ap = &s_scan_aps[index].ap;
    snprintf(label, label_cap, "%s", ap->ssid[0] ? ap->ssid : "(hidden)");
    snprintf(value, value_cap, "ch%u %s %d", (unsigned)ap->channel, wifi_auth_str(ap->authmode),
             (int)ap->rssi);
    *value_color = rssi_color(ui->th, ap->rssi);
}

static void wifi_scan_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(s_scan_count == 0) {
        int nw = gfx_text_width(s_scan_note, th->font_text);
        gfx_text(c, (TRIADA_SCREEN_W - nw) / 2, r.y + r.h / 2 - 8, s_scan_note, th->font_text,
                 th->dim);
        return;
    }
    TriadaRect lr = r;
    lr.y += 4;
    lr.h -= 4;
    ui_list_draw(c, th, lr, &s_scan_list, wifi_scan_row, ui);
}

static const TriadaScreenOps k_wifi_scan_ops = {
    .name = "wifi-scan",
    .enter = wifi_scan_enter,
    .input = wifi_scan_input,
    .draw = wifi_scan_draw,
};

static TriadaScreen k_wifi_scan = {
    .ops = &k_wifi_scan_ops,
    .title = "WiFi scan",
    .hints = "SEL connect  hold SEL rescan  hold UP back",
};

static TriadaScreen* wifi_scan_screen(void) {
    return &k_wifi_scan;
}

/* ------------------------------------------------------------------------- */
/* Phone time hotspot: open SoftAP + captive page; phone submits its clock   */
/* ------------------------------------------------------------------------- */

static bool s_phone_ap_ok;
static char s_phone_status[48];
static char s_phone_clock[12];

static void wifi_phone_clock_str(TriadaUi* ui, char* out, size_t cap) {
    TriadaDateTime dt;
    memset(&dt, 0, sizeof(dt));
    if(ui->p.get_datetime && ui->p.get_datetime(ui->p.ctx, &dt) && dt.valid) {
        snprintf(out, cap, "%02d:%02d:%02d", dt.hour, dt.min, dt.sec);
    } else {
        snprintf(out, cap, "--:--:--");
    }
}

static void wifi_phone_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    s_phone_ap_ok = triada_wifi_ap_start("TriadaOS-AP");
    snprintf(s_phone_status, sizeof(s_phone_status), "%s",
             s_phone_ap_ok ? triada_wifi_ap_status() : "AP start failed");
    wifi_phone_clock_str(ui, s_phone_clock, sizeof(s_phone_clock));
    ui->dirty = true;
}

static void wifi_phone_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    triada_wifi_ap_stop();
    s_phone_ap_ok = false;
}

static bool wifi_phone_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    (void)now_ms;
    if(!s_phone_ap_ok) return false;
    bool need = false;
    int64_t epoch = 0;
    if(triada_wifi_ap_poll(&epoch)) {
        triada_ui_time_changed(ui);
        triada_ui_toast(ui, "Time synced from phone");
        need = true;
    }
    const char* st = triada_wifi_ap_status();
    if(st && strcmp(st, s_phone_status) != 0) {
        snprintf(s_phone_status, sizeof(s_phone_status), "%s", st);
        need = true;
    }
    char clk[12];
    wifi_phone_clock_str(ui, clk, sizeof(clk));
    if(strcmp(clk, s_phone_clock) != 0) {
        snprintf(s_phone_clock, sizeof(s_phone_clock), "%s", clk);
        need = true;
    }
    return need;
}

static void wifi_phone_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int x = 10, y = r.y + 6, w = TRIADA_SCREEN_W - 20, h = r.h - 12;
    gfx_fill_round_rect(c, x, y, w, h, th->radius, th->surface);
    gfx_round_frame(c, x, y, w, h, th->radius, th->border);
    if(!s_phone_ap_ok) {
        const char* msg = "Hotspot start failed";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(msg, th->font_text)) / 2, y + h / 2 - 8,
                 msg, th->font_text, th->red);
        return;
    }
    gfx_text(c, x + 12, y + 8, "Phone time", th->font_title, th->accent_hi);
    gfx_text(c, x + w - 12 - gfx_text_width(s_phone_clock, th->font_title), y + 8, s_phone_clock,
             th->font_title, th->text);
    gfx_hline(c, x + 12, y + 30, w - 24, th->border);
    gfx_text(c, x + 12, y + 36, "1. Join WiFi: TriadaOS-AP (open)", th->font_text, th->text);
    gfx_text(c, x + 12, y + 50, "2. Open http://192.168.4.1", th->font_text, th->text);
    gfx_text(c, x + 12, y + 64, "   or tap the sign-in popup", th->font_text, th->dim);
    uint16_t scol = th->dim;
    if(strstr(s_phone_status, "time set from") != NULL) scol = th->green;
    else if(strstr(s_phone_status, "failed") != NULL) scol = th->red;
    else if(strstr(s_phone_status, "opened") != NULL) scol = th->yellow;
    gfx_text_clip(c, x + 12, y + 82, w - 24, s_phone_status, th->font_text, scol);
}

static const TriadaScreenOps k_wifi_phone_ops = {
    .name = "wifi-phone",
    .enter = wifi_phone_enter,
    .exit = wifi_phone_exit,
    .draw = wifi_phone_draw,
    .tick = wifi_phone_tick,
};

static TriadaScreen k_wifi_phone = {
    .ops = &k_wifi_phone_ops,
    .title = "Phone time hotspot",
    .hints = "hold UP back",
};

static TriadaScreen* wifi_phone_screen(void) {
    return &k_wifi_phone;
}

/* ------------------------------------------------------------------------- */
/* Deauth: target AP picker                                                  */
/* ------------------------------------------------------------------------- */

typedef struct {
    char ssid[33];
    uint8_t bssid[6];
    uint8_t channel;
} WifiTarget;

static WifiTarget s_target;
static triada_wifi_ap_ext_t s_dap_aps[WIFI_MAX_APS];
static int s_dap_count;
static TriadaList s_dap_list;
static char s_dap_note[48];
static char s_client_title[40];

static TriadaScreen* wifi_clients_screen(void);

static void wifi_dap_reload(TriadaUi* ui) {
    int n = triada_wifi_scan_ex(s_dap_aps, WIFI_MAX_APS);
    if(n < 0) {
        s_dap_count = 0;
        snprintf(s_dap_note, sizeof(s_dap_note), "Scan failed");
    } else {
        s_dap_count = n;
        if(n == 0) snprintf(s_dap_note, sizeof(s_dap_note), "No networks found");
        else s_dap_note[0] = '\0';
    }
    ui_list_init(&s_dap_list, s_dap_count, apps_rows(ui));
    if(ui) ui->dirty = true;
}

static void wifi_dap_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    wifi_dap_reload(ui);
}

static bool wifi_dap_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_dap_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_dap_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        if(s_dap_count == 0) {
            wifi_dap_reload(ui);
            return true;
        }
        const triada_wifi_ap_ext_t* ap = &s_dap_aps[s_dap_list.sel];
        snprintf(s_target.ssid, sizeof(s_target.ssid), "%s",
                 ap->ap.ssid[0] ? ap->ap.ssid : "(hidden)");
        memcpy(s_target.bssid, ap->bssid, 6);
        s_target.channel = ap->ap.channel;
        snprintf(s_client_title, sizeof(s_client_title), "Deauth %.18s", s_target.ssid);
        ui_push(ui, wifi_clients_screen(), +1);
        return true;
    }
    return false;
}

static void wifi_dap_row(
    void* ctx,
    int index,
    bool selected,
    char* label,
    size_t label_cap,
    char* value,
    size_t value_cap,
    uint16_t* value_color) {
    TriadaUi* ui = (TriadaUi*)ctx;
    (void)selected;
    if(index < 0 || index >= s_dap_count) return;
    const triada_wifi_ap_t* ap = &s_dap_aps[index].ap;
    snprintf(label, label_cap, "%s", ap->ssid[0] ? ap->ssid : "(hidden)");
    snprintf(value, value_cap, "ch%u %d", (unsigned)ap->channel, (int)ap->rssi);
    *value_color = rssi_color(ui->th, ap->rssi);
}

static void wifi_dap_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(s_dap_count == 0) {
        int nw = gfx_text_width(s_dap_note, th->font_text);
        gfx_text(c, (TRIADA_SCREEN_W - nw) / 2, r.y + r.h / 2 - 8, s_dap_note, th->font_text,
                 th->dim);
        return;
    }
    TriadaRect lr = r;
    lr.y += 4;
    lr.h -= 4;
    ui_list_draw(c, th, lr, &s_dap_list, wifi_dap_row, ui);
}

static const TriadaScreenOps k_wifi_dap_ops = {
    .name = "wifi-deauth-ap",
    .enter = wifi_dap_enter,
    .input = wifi_dap_input,
    .draw = wifi_dap_draw,
};

static TriadaScreen k_wifi_dap = {
    .ops = &k_wifi_dap_ops,
    .title = "Deauth: pick AP",
    .hints = "UP/DW move   SEL select   hold UP back",
};

static TriadaScreen* wifi_deauth_screen(void) {
    return &k_wifi_dap;
}

/* ------------------------------------------------------------------------- */
/* Deauth: clients + burst                                                   */
/* ------------------------------------------------------------------------- */

static uint8_t s_clients[WIFI_MAX_CLIENTS][6];
static int s_client_count;
static TriadaList s_client_list;
static char s_client_note[48];

static void wifi_deauth_confirm(TriadaUi* ui, void* ctx) {
    (void)ctx;
    int sel = s_client_list.sel;
    int r;
    if(sel <= 0) {
        r = triada_wifi_deauth_ex(s_target.bssid, s_target.channel, NULL, 0, 3000);
    } else {
        r = triada_wifi_deauth_ex(s_target.bssid, s_target.channel, s_clients[sel - 1], 1, 3000);
    }
    if(r >= 0) {
        char msg[40];
        snprintf(msg, sizeof(msg), "Deauth sent: %d frames", r);
        triada_ui_toast(ui, msg);
    } else {
        triada_ui_toast(ui, "Deauth failed");
    }
}

static void wifi_clients_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    int n = triada_wifi_ap_clients(s_target.bssid, s_clients, WIFI_MAX_CLIENTS, 4000);
    if(n < 0) {
        s_client_count = 0;
        snprintf(s_client_note, sizeof(s_client_note), "Capture failed");
    } else {
        s_client_count = n > WIFI_MAX_CLIENTS ? WIFI_MAX_CLIENTS : n;
        if(s_client_count == 0) snprintf(s_client_note, sizeof(s_client_note), "No clients heard - try broadcast");
        else s_client_note[0] = '\0';
    }
    ui_list_init(&s_client_list, 1 + s_client_count, apps_rows(ui));
    if(ui) ui->dirty = true;
}

static bool wifi_clients_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_client_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_client_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        ui_confirm(ui, "Send deauth?", "Reason 7 frames for 3 s", "send", wifi_deauth_confirm, NULL);
        return true;
    }
    return false;
}

static void wifi_clients_row(
    void* ctx,
    int index,
    bool selected,
    char* label,
    size_t label_cap,
    char* value,
    size_t value_cap,
    uint16_t* value_color) {
    (void)ctx;
    (void)selected;
    (void)value_color;
    if(index == 0) {
        snprintf(label, label_cap, "All clients (broadcast)");
        snprintf(value, value_cap, "all");
        return;
    }
    const uint8_t* m = s_clients[index - 1];
    snprintf(label, label_cap, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
    value[0] = '\0';
}

static void wifi_clients_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int y0 = r.y + 3;
    if(s_client_note[0]) {
        gfx_text_clip(c, 10, y0, TRIADA_SCREEN_W - 20, s_client_note, th->font_text, th->yellow);
    }
    TriadaRect lr = r;
    lr.y += 18;
    lr.h -= 18;
    ui_list_draw(c, th, lr, &s_client_list, wifi_clients_row, ui);
}

static const TriadaScreenOps k_wifi_clients_ops = {
    .name = "wifi-deauth-clients",
    .enter = wifi_clients_enter,
    .input = wifi_clients_input,
    .draw = wifi_clients_draw,
};

static TriadaScreen k_wifi_clients = {
    .ops = &k_wifi_clients_ops,
    .title = "",
    .hints = "UP/DW move   SEL deauth   hold UP back",
};

static TriadaScreen* wifi_clients_screen(void) {
    k_wifi_clients.title = s_client_title;
    return &k_wifi_clients;
}

/* ------------------------------------------------------------------------- */
/* Factory                                                                   */
/* ------------------------------------------------------------------------- */

TriadaScreen* app_wifi_screen(void) {
    return &k_wifi_menu;
}
