/* WiFi app: SNTP time sync (credentials from /ext/triadaos/wifi.txt on SD),
 * network scan and deauthentication (AP picker -> passive client capture ->
 * confirm -> reason-7 burst). */

#include "apps_internal.h"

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

static void wifi_sntp_run(TriadaUi* ui) {
    char ssid[33], pass[65];
    if(!wifi_load_creds(ssid, sizeof(ssid), pass, sizeof(pass))) {
        triada_ui_toast(ui, "No wifi.txt on SD");
        return;
    }
    if(!triada_wifi_connect(ssid, pass, 15000)) {
        uint8_t r = triada_wifi_last_disconnect_reason();
        if(r == 15) triada_ui_toast(ui, "Wrong password");
        else if(r == 201) triada_ui_toast(ui, "Network not found");
        else if(r == 0) triada_ui_toast(ui, "No answer from network");
        else {
            char msg[40];
            snprintf(msg, sizeof(msg), "Connect failed (r=%u)", (unsigned)r);
            triada_ui_toast(ui, msg);
        }
        return;
    }
    /* Give DHCP/DNS a moment to settle (Bruce waits before NTP as well). */
    triada_board_delay_us(NULL, 300000);
    bool ok = triada_wifi_sntp_sync(10000);
    triada_wifi_disconnect();
    if(ok) {
        triada_ui_time_changed(ui);
        triada_ui_toast(ui, "Time synced (SNTP)");
    } else {
        triada_ui_toast(ui, "SNTP sync failed");
    }
}

static TriadaScreen* wifi_scan_screen(void);
static TriadaScreen* wifi_deauth_screen(void);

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
            wifi_sntp_run(ui);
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
/* Scan networks                                                             */
/* ------------------------------------------------------------------------- */

static triada_wifi_ap_ext_t s_scan_aps[WIFI_MAX_APS];
static int s_scan_count;
static TriadaList s_scan_list;
static char s_scan_note[48];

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
    .hints = "UP/DW scroll   SEL rescan   hold UP back",
};

static TriadaScreen* wifi_scan_screen(void) {
    return &k_wifi_scan;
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
