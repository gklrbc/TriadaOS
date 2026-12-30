/* 2.4 GHz app (nRF24L01+): RPD spectrum (125 channels), jammer presets,
 * BLE advertising spam over nRF24 and a register diagnostic page. */

#include "apps_internal.h"

#include <stdio.h>
#include <string.h>

#include "triada_board.h"
#include "triada_nrf24.h"
#include "triada_wifi.h"

#define NRF_CHANNELS 125
#define JAM_STRAT_COUNT (TRIADA_NRF_STRAT_NOACK_SPAM + 1)

static triada_nrf24_t s_nrf;
static bool s_nrf_inited;
static bool s_nrf_ready;

static uint32_t nrf_micros_cb(void* ctx) {
    (void)ctx;
    return triada_board_micros();
}

static bool nrf_ensure(void) {
    if(s_nrf_inited) return s_nrf_ready;
    triada_nrf24_transport_t t = {
        .ctx = NULL,
        .spi_txrx = triada_board_nrf24_spi_txrx,
        .ce_set = triada_board_nrf24_ce,
        .delay_us = triada_board_delay_us,
        .micros = nrf_micros_cb,
    };
    s_nrf_inited = true;
    s_nrf_ready = triada_nrf24_init(&s_nrf, &t) && triada_nrf24_probe(&s_nrf);
    return s_nrf_ready;
}

/* ------------------------------------------------------------------------- */
/* Root menu                                                                 */
/* ------------------------------------------------------------------------- */

enum {
    NRF_ITEM_SPECTRUM = 0,
    NRF_ITEM_JAMMER,
    NRF_ITEM_BLESPAM,
    NRF_ITEM_MOUSEJACK,
    NRF_ITEM_SNIFFER,
    NRF_ITEM_DIAG,
    NRF_ITEM_COUNT
};

static TriadaList s_menu_list;

static TriadaScreen* nrf_spectrum_screen(void);
static TriadaScreen* nrf_jammer_screen(void);
static TriadaScreen* nrf_blespam_screen(void);
static TriadaScreen* nrf_mj_screen(void);
static TriadaScreen* nrf_sniffer_screen(void);
static TriadaScreen* nrf_diag_screen(void);

static void nrf_menu_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    nrf_ensure();
    ui_list_init(&s_menu_list, NRF_ITEM_COUNT, apps_rows(ui));
}

static bool nrf_menu_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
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
        if(!nrf_ensure()) {
            triada_ui_toast(ui, "nRF24 not detected");
            return true;
        }
        switch((int)s_menu_list.sel) {
        case NRF_ITEM_SPECTRUM:
            ui_push(ui, nrf_spectrum_screen(), +1);
            break;
        case NRF_ITEM_JAMMER:
            ui_push(ui, nrf_jammer_screen(), +1);
            break;
        case NRF_ITEM_BLESPAM:
            ui_push(ui, nrf_blespam_screen(), +1);
            break;
        case NRF_ITEM_MOUSEJACK:
            ui_push(ui, nrf_mj_screen(), +1);
            break;
        case NRF_ITEM_SNIFFER:
            ui_push(ui, nrf_sniffer_screen(), +1);
            break;
        default:
            ui_push(ui, nrf_diag_screen(), +1);
            break;
        }
        return true;
    }
    return false;
}

static void nrf_menu_row(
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
    case NRF_ITEM_SPECTRUM:
        snprintf(label, label_cap, "Spectrum 125 ch");
        value[0] = '\0';
        break;
    case NRF_ITEM_JAMMER:
        snprintf(label, label_cap, "Jammer");
        value[0] = '\0';
        break;
    case NRF_ITEM_BLESPAM:
        snprintf(label, label_cap, "BLE spam (nRF24)");
        value[0] = '\0';
        break;
    case NRF_ITEM_MOUSEJACK:
        snprintf(label, label_cap, "MouseJack");
        value[0] = '\0';
        break;
    case NRF_ITEM_SNIFFER:
        snprintf(label, label_cap, "ESB sniffer (raw)");
        value[0] = '\0';
        break;
    case NRF_ITEM_DIAG:
        snprintf(label, label_cap, "Chip status");
        if(s_nrf_ready) {
            snprintf(value, value_cap, "ok");
            *value_color = ui->th->green;
        } else {
            snprintf(value, value_cap, "absent");
            *value_color = ui->th->red;
        }
        break;
    default:
        label[0] = '\0';
        break;
    }
}

static void nrf_menu_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_menu_list, nrf_menu_row, ui);
}

static const TriadaScreenOps k_nrf_menu_ops = {
    .name = "nrf24-menu",
    .enter = nrf_menu_enter,
    .input = nrf_menu_input,
    .draw = nrf_menu_draw,
};

static TriadaScreen k_nrf_menu = {
    .ops = &k_nrf_menu_ops,
    .title = "2.4 GHz",
    .hints = "UP/DW move   SEL open   hold UP back",
};

/* ------------------------------------------------------------------------- */
/* Spectrum (RPD, 125 channels)                                              */
/* ------------------------------------------------------------------------- */

static uint8_t s_spec_raw[NRF_CHANNELS];
static float s_spec_hold[NRF_CHANNELS];
static uint32_t s_spec_last_ms;

static void nrf_spectrum_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    nrf_ensure();
    memset(s_spec_raw, 0, sizeof(s_spec_raw));
    memset(s_spec_hold, 0, sizeof(s_spec_hold));
    s_spec_last_ms = 0;
    ui->dirty = true;
}

static void nrf_spectrum_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    if(s_nrf_ready) triada_nrf24_power_down(&s_nrf);
}

static bool nrf_spectrum_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    if(!s_nrf_ready) return false;
    if(s_spec_last_ms != 0 && (now_ms - s_spec_last_ms) < 90u) return false;
    s_spec_last_ms = now_ms;

    triada_board_spi_lock();
    bool ok = triada_nrf24_spectrum_scan(&s_nrf, 0, s_spec_raw, NRF_CHANNELS, 140);
    triada_board_spi_unlock();
    if(!ok) return false;

    for(int i = 0; i < NRF_CHANNELS; i++) {
        if(s_spec_raw[i]) {
            s_spec_hold[i] = 1.0f;
        } else {
            s_spec_hold[i] *= 0.86f;
            if(s_spec_hold[i] < 0.02f) s_spec_hold[i] = 0.0f;
        }
    }
    return true;
}

static void nrf_spectrum_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(!s_nrf_ready) {
        const char* msg = "nRF24 not detected";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(msg, th->font_text)) / 2, r.y + r.h / 2 - 8,
                 msg, th->font_text, th->red);
        return;
    }

    const int x0 = 8, span = 304;
    const int bottom = r.y + 102;
    const int max_h = 86;

    gfx_hline(c, x0 - 2, bottom + 1, span + 4, th->border);
    for(int i = 0; i < NRF_CHANNELS; i++) {
        int x = x0 + i * span / NRF_CHANNELS;
        int h = 2 + (int)(s_spec_hold[i] * (float)max_h + 0.5f);
        uint16_t col = th->border;
        if(s_spec_hold[i] >= 0.99f) col = th->accent_hi;
        else if(s_spec_hold[i] > 0.5f) col = th->accent;
        else if(s_spec_hold[i] > 0.05f) col = th->accent_lo;
        gfx_fill_rect(c, x, bottom - h, 2, h, col);
    }
    /* BLE advertising channels 2 / 26 / 80 ticks under the baseline */
    static const uint8_t ble_ch[3] = {2, 26, 80};
    for(int i = 0; i < 3; i++) {
        int x = x0 + ble_ch[i] * span / NRF_CHANNELS;
        gfx_fill_rect(c, x, bottom + 3, 2, 3, th->yellow);
    }

    const char* lo = "2400";
    const char* hi = "2524 MHz";
    const char* mid = "RPD activity";
    gfx_text(c, x0, r.y + 111, lo, th->font_text, th->dim);
    gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(mid, th->font_text)) / 2, r.y + 111, mid,
             th->font_text, th->accent_hi);
    gfx_text(c, TRIADA_SCREEN_W - 8 - gfx_text_width(hi, th->font_text), r.y + 111, hi,
             th->font_text, th->dim);
}

static const TriadaScreenOps k_nrf_spectrum_ops = {
    .name = "nrf24-spectrum",
    .enter = nrf_spectrum_enter,
    .exit = nrf_spectrum_exit,
    .draw = nrf_spectrum_draw,
    .tick = nrf_spectrum_tick,
};

static TriadaScreen k_nrf_spectrum = {
    .ops = &k_nrf_spectrum_ops,
    .title = "nRF24 spectrum",
    .hints = "hold UP back",
};

static TriadaScreen* nrf_spectrum_screen(void) {
    return &k_nrf_spectrum;
}

/* ------------------------------------------------------------------------- */
/* Jammer (Momentum nRF24 mechanics):                                        */
/*   Source: Protocol preset / WiFi AP (ESP scan, 20 MHz band) /             */
/*           Activity (RPD sweep top-8 channels, or wide 0..79)              */
/* ------------------------------------------------------------------------- */

enum { JAM_SRC_PROTOCOL = 0, JAM_SRC_WIFI, JAM_SRC_ACTIVITY, JAM_SRC_COUNT };

#define JAM_ACT_CH_COUNT 80 /* channels 0..79 (2400..2479 MHz) */
#define JAM_ACT_TARGETS 8
#define JAM_ACT_SCAN_MS 10000u
#define JAM_WIFI_MAX_APS 16

enum {
    JAM_ITEM_SOURCE = 0,
    JAM_ITEM_TARGET,
    JAM_ITEM_STRAT,
    JAM_ITEM_CH,
    JAM_ITEM_PA,
    JAM_ITEM_RATE,
    JAM_ITEM_DWELL,
    JAM_ITEM_RAND,
    JAM_ITEM_BURST,
    JAM_ITEM_RUN,
    JAM_ITEM_STATUS,
    JAM_ITEM_COUNT
};

static TriadaList s_jam_list;
static uint8_t s_jam_source = JAM_SRC_PROTOCOL;
static triada_nrf_jam_preset_t s_jam_preset = TRIADA_NRF_JAM_BT_CLASSIC;
static triada_nrf_jam_strategy_t s_jam_strat = TRIADA_NRF_STRAT_AUTO;
static uint8_t s_jam_fixed_ch = 40;
static uint8_t s_jam_pa = 3; /* 0..3 -> -18..0 dBm */
static uint8_t s_jam_rate = 0; /* 0=1M, 1=2M, 2=250k */
static uint8_t s_jam_dwell_idx = 0; /* 0=max speed */
static bool s_jam_rand = false;
static uint8_t s_jam_burst_idx = 2; /* 6 */
static const uint32_t k_jam_dwell[5] = {0, 130, 200, 400, 800};
static const uint8_t k_jam_burst[6] = {1, 2, 4, 8, 16, 32};
static bool s_jam_active;
static uint32_t s_jam_start_ms;
static uint32_t s_jam_last_ui_ms;
static uint32_t s_jam_last_hops;
static uint32_t s_jam_hops_per_s;

/* WiFi scan cache (source = WiFi). */
static triada_wifi_ap_t s_jam_aps[JAM_WIFI_MAX_APS];
static int s_jam_ap_count;
static int s_jam_ap_sel;
static bool s_jam_wifi_scanned;

/* RPD activity scan cache (source = Activity). */
static bool s_jam_act_scanned;
static bool s_jam_act_wide;
static uint8_t s_jam_act_count;
static uint8_t s_jam_act_ch[JAM_ACT_TARGETS];
static uint16_t s_jam_act_hits[JAM_ACT_TARGETS];

/* Channel list handed to the driver while jamming; must stay valid. */
static uint8_t s_jam_channels[128];
static size_t s_jam_channels_count;

static TriadaScreen* nrf_actscan_screen(void);

/* Activity scan live state. */
static uint8_t s_act_raw[JAM_ACT_CH_COUNT];
static uint16_t s_act_hits_acc[JAM_ACT_CH_COUNT];
static uint32_t s_act_start_ms;
static uint32_t s_act_sweeps;
static uint32_t s_act_last_ms;
static uint8_t s_act_progress;

/* WiFi channel center (MHz) -> 20 MHz band -> nRF24 channel range. */
static void jam_wifi_band_channels(uint8_t wifi_ch, uint8_t* out, size_t* count) {
    int center;
    if(wifi_ch == 14) center = 2484;
    else {
        int c = (int)wifi_ch;
        if(c < 1) c = 1;
        if(c > 13) c = 13;
        center = 2412 + (c - 1) * 5;
    }
    int lo = center - 10;
    int hi = center + 10;
    if(lo < 2400) lo = 2400;
    if(hi > 2524) hi = 2524;
    size_t n = 0;
    for(int ch = lo - 2400; ch <= hi - 2400 && n < 128u; ch++) out[n++] = (uint8_t)ch;
    *count = n;
}

/* Build the active channel set for the current source. Returns 0 when the
 * source still needs a scan or has no target. */
static size_t jam_build_channels(uint8_t* out, size_t cap) {
    if(s_jam_source == JAM_SRC_WIFI) {
        if(!s_jam_wifi_scanned || s_jam_ap_count <= 0) return 0;
        int idx = s_jam_ap_sel;
        if(idx < 0 || idx >= s_jam_ap_count) idx = 0;
        size_t n = 0;
        jam_wifi_band_channels(s_jam_aps[idx].channel, out, &n);
        return (n > cap) ? cap : n;
    }
    if(s_jam_source == JAM_SRC_ACTIVITY) {
        if(!s_jam_act_scanned) return 0;
        size_t n = 0;
        if(s_jam_act_wide || s_jam_act_count == 0) {
            /* Wide sweep over the scanned band. */
            for(uint8_t ch = 0; ch < JAM_ACT_CH_COUNT && n < cap; ch++) out[n++] = ch;
        } else {
            /* Only the channels that showed activity during the scan. */
            n = s_jam_act_count;
            if(n > cap) n = cap;
            for(size_t i = 0; i < n; i++) out[i] = s_jam_act_ch[i];
        }
        return n;
    }
    /* Protocol preset source. */
    if(s_jam_preset == TRIADA_NRF_JAM_FIXED_CH) {
        if(cap < 1u) return 0;
        out[0] = (s_jam_fixed_ch > 84u) ? 84u : s_jam_fixed_ch;
        return 1u;
    }
    if(s_jam_preset == TRIADA_NRF_JAM_FULL) {
        size_t n = 0;
        for(uint8_t ch = 0; ch <= 84u && n < cap; ch++) out[n++] = ch;
        return n;
    }
    size_t n = 0;
    const uint8_t* list = triada_nrf_jam_preset_channels(s_jam_preset, &n);
    if(!list) return 0;
    size_t k = (n > cap) ? cap : n;
    for(size_t i = 0; i < k; i++) out[i] = list[i];
    return k;
}

static void nrf_jam_scan_wifi(TriadaUi* ui) {
    if(!s_nrf_ready) return;
    char msg[40];
    snprintf(msg, sizeof(msg), "Scanning WiFi...");
    triada_ui_toast(ui, msg);
    s_jam_ap_count = 0;
    s_jam_ap_sel = 0;
    s_jam_wifi_scanned = false;
    int n = triada_wifi_scan(s_jam_aps, JAM_WIFI_MAX_APS);
    if(n < 0) {
        triada_ui_toast(ui, "WiFi scan failed");
        return;
    }
    s_jam_ap_count = (n > JAM_WIFI_MAX_APS) ? JAM_WIFI_MAX_APS : n;
    s_jam_wifi_scanned = true;
    if(s_jam_ap_count == 0) {
        triada_ui_toast(ui, "No WiFi APs found");
    } else {
        snprintf(msg, sizeof(msg), "Found %d AP%s", s_jam_ap_count, (s_jam_ap_count == 1) ? "" : "s");
        triada_ui_toast(ui, msg);
    }
    ui->dirty = true;
}

/* Greedy top-N channels by RPD hit count; zero-hit channels excluded. */
static uint8_t jam_pick_activity_targets(const uint16_t* hits, uint8_t* out_ch, uint16_t* out_hits) {
    bool used[JAM_ACT_CH_COUNT];
    memset(used, 0, sizeof(used));
    uint8_t n = 0;
    for(int k = 0; k < JAM_ACT_TARGETS; k++) {
        int best = -1;
        uint16_t best_h = 0;
        for(int ch = 0; ch < JAM_ACT_CH_COUNT; ch++) {
            if(used[ch]) continue;
            if(hits[ch] > best_h) {
                best_h = hits[ch];
                best = ch;
            }
        }
        if(best < 0 || best_h == 0) break;
        used[best] = true;
        out_ch[n] = (uint8_t)best;
        out_hits[n] = best_h;
        n++;
    }
    return n;
}

static void nrf_actscan_finalize(TriadaUi* ui) {
    s_jam_act_count = jam_pick_activity_targets(s_act_hits_acc, s_jam_act_ch, s_jam_act_hits);
    s_jam_act_wide = (s_jam_act_count == 0);
    s_jam_act_scanned = true;
    char msg[40];
    if(s_jam_act_count == 0) {
        snprintf(msg, sizeof(msg), "No activity: Wide 0-79");
    } else {
        snprintf(msg, sizeof(msg), "Targets: %u ch", (unsigned)s_jam_act_count);
    }
    triada_ui_toast(ui, msg);
    ui->dirty = true;
}

/* ---- Activity scan screen: live RPD sweep, 10 s ---- */

static void nrf_actscan_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    nrf_ensure();
    memset(s_act_raw, 0, sizeof(s_act_raw));
    memset(s_act_hits_acc, 0, sizeof(s_act_hits_acc));
    s_act_start_ms = ui_millis(ui);
    s_act_sweeps = 0;
    s_act_last_ms = 0;
    s_act_progress = 0;
    ui->dirty = true;
}

static bool nrf_actscan_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    if(!s_nrf_ready) return false;
    if(s_act_last_ms != 0 && (now_ms - s_act_last_ms) < 15u) return false;
    s_act_last_ms = now_ms;

    triada_board_spi_lock();
    bool ok = triada_nrf24_spectrum_scan(&s_nrf, 0, s_act_raw, JAM_ACT_CH_COUNT, 140);
    triada_board_spi_unlock();
    if(ok) {
        s_act_sweeps++;
        for(int i = 0; i < JAM_ACT_CH_COUNT; i++) {
            if(s_act_raw[i]) {
                if(s_act_hits_acc[i] < 0xFFFFu) s_act_hits_acc[i]++;
            }
        }
    }
    uint32_t el = now_ms - s_act_start_ms;
    s_act_progress = (el >= JAM_ACT_SCAN_MS) ? 100u : (uint8_t)((el * 100u) / JAM_ACT_SCAN_MS);
    if(el >= JAM_ACT_SCAN_MS) {
        nrf_actscan_finalize(ui);
        ui_pop(ui); /* back to the jammer with the new Top-N targets */
    }
    return true;
}

static bool nrf_actscan_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(key == TRIADA_KEY_BACK) return false; /* cancel: keep previous cache */
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        nrf_actscan_finalize(ui);
        ui_pop(ui);
        return true;
    }
    return true;
}

static void nrf_actscan_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(!s_nrf_ready) {
        const char* msg = "nRF24 not detected";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(msg, th->font_text)) / 2, r.y + r.h / 2 - 8,
                 msg, th->font_text, th->red);
        return;
    }
    const int x0 = 8, span = 304;
    const int graph_y = r.y + 20;
    const int max_h = 54;
    const int bottom = graph_y + max_h;

    char head[40];
    snprintf(head, sizeof(head), "RPD activity scan  %u%%  sweeps %lu", (unsigned)s_act_progress,
             (unsigned long)s_act_sweeps);
    gfx_text(c, x0, r.y + 2, head, th->font_text, th->accent_hi);

    uint16_t maxhit = 1;
    for(int i = 0; i < JAM_ACT_CH_COUNT; i++) {
        if(s_act_hits_acc[i] > maxhit) maxhit = s_act_hits_acc[i];
    }
    gfx_hline(c, x0 - 2, bottom + 1, span + 4, th->border);
    for(int i = 0; i < JAM_ACT_CH_COUNT; i++) {
        int x = x0 + i * span / JAM_ACT_CH_COUNT;
        int h = s_act_hits_acc[i] ? (3 + (int)((uint32_t)s_act_hits_acc[i] * (uint32_t)(max_h - 3) / maxhit)) : 0;
        if(h == 0) continue;
        uint16_t col = (s_act_hits_acc[i] * 2u >= maxhit) ? th->accent_hi : th->accent;
        gfx_fill_rect(c, x, bottom - h, 2, h, col);
    }
    /* BLE advertising channels 2 / 26 / 80 ticks under the baseline */
    static const uint8_t ble_ch[3] = {2, 26, 80};
    for(int i = 0; i < 3; i++) {
        int x = x0 + ble_ch[i] * span / JAM_ACT_CH_COUNT;
        gfx_fill_rect(c, x, bottom + 3, 2, 3, th->yellow);
    }
    /* progress bar */
    const int py = bottom + 12;
    gfx_fill_round_rect(c, x0, py, span, 8, 3, th->border);
    int pw = span * (int)s_act_progress / 100;
    if(pw > 2) gfx_fill_round_rect(c, x0, py, pw, 8, 3, th->accent);
    const char* l1 = "2400";
    const char* l2 = "2479 MHz";
    const char* l3 = "SEL done   hold UP cancel";
    gfx_text(c, x0, py + 12, l1, th->font_text, th->dim);
    gfx_text(c, TRIADA_SCREEN_W - 8 - gfx_text_width(l2, th->font_text), py + 12, l2, th->font_text, th->dim);
    gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(l3, th->font_text)) / 2, py + 12, l3, th->font_text, th->muted);
}

static const TriadaScreenOps k_nrf_actscan_ops = {
    .name = "nrf24-actscan",
    .enter = nrf_actscan_enter,
    .input = nrf_actscan_input,
    .draw = nrf_actscan_draw,
    .tick = nrf_actscan_tick,
};

static TriadaScreen k_nrf_actscan = {
    .ops = &k_nrf_actscan_ops,
    .title = "Activity scan",
    .hints = "scanning 0..79 for active channels",
};

static TriadaScreen* nrf_actscan_screen(void) {
    return &k_nrf_actscan;
}

/* ---- jammer start / stop ---- */

static void nrf_jam_start(TriadaUi* ui) {
    s_jam_channels_count = jam_build_channels(s_jam_channels, sizeof(s_jam_channels));
    if(s_jam_channels_count == 0) {
        if(s_jam_source == JAM_SRC_WIFI) triada_ui_toast(ui, "WiFi: run scan first");
        else if(s_jam_source == JAM_SRC_ACTIVITY) triada_ui_toast(ui, "Activity: run scan first");
        else triada_ui_toast(ui, "No channels to jam");
        return;
    }
    triada_nrf_jam_cfg_t cfg;
    triada_nrf_jam_defaults(&cfg, s_jam_preset);
    cfg.strategy = s_jam_strat;
    cfg.fixed_ch = s_jam_fixed_ch;
    cfg.pa_level = s_jam_pa;
    cfg.data_rate = s_jam_rate;
    cfg.dwell_us = k_jam_dwell[s_jam_dwell_idx % 5u];
    cfg.random_hop = s_jam_rand;
    cfg.burst_count = k_jam_burst[s_jam_burst_idx % 6u];
    triada_board_spi_lock();
    const bool jam_ok = triada_nrf_jam_start_list(&s_nrf, &cfg, s_jam_channels, s_jam_channels_count);
    triada_board_spi_unlock();
    if(!jam_ok) {
        triada_ui_toast(ui, "Jammer start failed");
        return;
    }
    s_jam_active = true;
    s_jam_start_ms = ui_millis(ui);
    s_jam_last_ui_ms = s_jam_start_ms;
    s_jam_last_hops = 0;
    s_jam_hops_per_s = 0;
    char msg[40];
    snprintf(msg, sizeof(msg), "Jamming %u ch", (unsigned)s_jam_channels_count);
    triada_ui_toast(ui, msg);
}

static void nrf_jam_stop(void) {
    if(!s_jam_active) return;
    triada_board_spi_lock();
    triada_nrf_jam_stop(&s_nrf);
    triada_board_spi_unlock();
    s_jam_active = false;
}

static void nrf_jammer_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    nrf_ensure();
    s_jam_active = false;
    ui_list_init(&s_jam_list, JAM_ITEM_COUNT, apps_rows(ui));
}

static void nrf_jammer_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    nrf_jam_stop();
    if(s_nrf_ready) triada_nrf24_power_down(&s_nrf);
}

static void nrf_jam_cycle(int delta) {
    int sel = s_jam_list.sel;
    if(sel == JAM_ITEM_SOURCE) {
        int s = ((int)s_jam_source + delta) % JAM_SRC_COUNT;
        if(s < 0) s += JAM_SRC_COUNT;
        s_jam_source = (uint8_t)s;
    } else if(sel == JAM_ITEM_TARGET) {
        if(s_jam_source == JAM_SRC_PROTOCOL) {
            int p = ((int)s_jam_preset + delta) % (int)TRIADA_NRF_JAM_PRESET_COUNT;
            if(p < 0) p += (int)TRIADA_NRF_JAM_PRESET_COUNT;
            s_jam_preset = (triada_nrf_jam_preset_t)p;
        } else if(s_jam_source == JAM_SRC_WIFI) {
            if(s_jam_wifi_scanned && s_jam_ap_count > 0) {
                s_jam_ap_sel = (s_jam_ap_sel + s_jam_ap_count + delta) % s_jam_ap_count;
            }
        } else {
            /* Activity: Smart <-> Wide (only when Top-N targets exist). */
            if(s_jam_act_scanned && s_jam_act_count > 0) s_jam_act_wide = !s_jam_act_wide;
        }
    } else if(sel == JAM_ITEM_STRAT) {
        int st = ((int)s_jam_strat + delta) % JAM_STRAT_COUNT;
        if(st < 0) st += JAM_STRAT_COUNT;
        s_jam_strat = (triada_nrf_jam_strategy_t)st;
    } else if(sel == JAM_ITEM_CH) {
        int ch = (int)s_jam_fixed_ch + delta;
        if(ch < 0) ch = 84;
        if(ch > 84) ch = 0;
        s_jam_fixed_ch = (uint8_t)ch;
    } else if(sel == JAM_ITEM_PA) {
        int v = ((int)s_jam_pa + delta + 4) % 4;
        s_jam_pa = (uint8_t)v;
    } else if(sel == JAM_ITEM_RATE) {
        int v = ((int)s_jam_rate + delta + 3) % 3;
        s_jam_rate = (uint8_t)v;
    } else if(sel == JAM_ITEM_DWELL) {
        int v = ((int)s_jam_dwell_idx + delta + 5) % 5;
        s_jam_dwell_idx = (uint8_t)v;
    } else if(sel == JAM_ITEM_RAND) {
        s_jam_rand = !s_jam_rand;
    } else if(sel == JAM_ITEM_BURST) {
        int v = ((int)s_jam_burst_idx + delta + 6) % 6;
        s_jam_burst_idx = (uint8_t)v;
    }
}

static bool nrf_jammer_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_jam_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_jam_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_LEFT && ev == TRIADA_KEY_SHORT) {
        if(s_jam_active) triada_ui_toast(ui, "Stop jammer first");
        else {
            nrf_jam_cycle(-1);
            ui->dirty = true;
        }
        return true;
    }
    if(key == TRIADA_KEY_RIGHT && ev == TRIADA_KEY_SHORT) {
        if(s_jam_active) triada_ui_toast(ui, "Stop jammer first");
        else {
            nrf_jam_cycle(+1);
            ui->dirty = true;
        }
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        int sel = s_jam_list.sel;
        if(!s_nrf_ready) {
            triada_ui_toast(ui, "nRF24 not detected");
            return true;
        }
        if(sel == JAM_ITEM_RUN) {
            if(s_jam_active) {
                nrf_jam_stop();
                triada_ui_toast(ui, "Jammer stopped");
            } else {
                nrf_jam_start(ui);
            }
            ui->dirty = true;
        } else if(sel == JAM_ITEM_STATUS) {
            return true;
        } else if(s_jam_active) {
            triada_ui_toast(ui, "Stop jammer first");
        } else if(sel == JAM_ITEM_TARGET && s_jam_source == JAM_SRC_WIFI) {
            nrf_jam_scan_wifi(ui);
        } else if(sel == JAM_ITEM_TARGET && s_jam_source == JAM_SRC_ACTIVITY) {
            ui_push(ui, nrf_actscan_screen(), +1);
        } else {
            nrf_jam_cycle(+1);
            ui->dirty = true;
        }
        return true;
    }
    return false;
}

static bool nrf_jammer_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    if(!s_jam_active || !s_nrf_ready) return false;

    triada_board_spi_lock();
    triada_nrf_jam_step(&s_nrf, 5000);
    triada_board_spi_unlock();

    if((now_ms - s_jam_last_ui_ms) >= 250u) {
        uint32_t hops = triada_nrf_jam_hops(&s_nrf);
        uint32_t dt = now_ms - s_jam_last_ui_ms;
        if(dt > 0) s_jam_hops_per_s = (uint32_t)((uint64_t)(hops - s_jam_last_hops) * 1000u / dt);
        s_jam_last_hops = hops;
        s_jam_last_ui_ms = now_ms;
        return true;
    }
    return false;
}

static void nrf_jammer_row(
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
    case JAM_ITEM_SOURCE: {
        static const char* const k_src[JAM_SRC_COUNT] = {"Protocol", "WiFi", "Activity"};
        snprintf(label, label_cap, "Source");
        snprintf(value, value_cap, "%s", k_src[s_jam_source % JAM_SRC_COUNT]);
        break;
    }
    case JAM_ITEM_TARGET:
        if(s_jam_source == JAM_SRC_PROTOCOL) {
            snprintf(label, label_cap, "Preset");
            snprintf(value, value_cap, "%s", triada_nrf_jam_preset_name(s_jam_preset));
        } else if(s_jam_source == JAM_SRC_WIFI) {
            snprintf(label, label_cap, "WiFi AP");
            if(!s_jam_wifi_scanned) {
                snprintf(value, value_cap, "Scan (SEL)");
                *value_color = ui->th->accent_hi;
            } else if(s_jam_ap_count <= 0) {
                snprintf(value, value_cap, "No APs (SEL=scan)");
                *value_color = ui->th->yellow;
            } else {
                int idx = s_jam_ap_sel;
                if(idx < 0 || idx >= s_jam_ap_count) idx = 0;
                const char* ssid = s_jam_aps[idx].ssid[0] ? s_jam_aps[idx].ssid : "<hidden>";
                snprintf(value, value_cap, "%.14s ch%u", ssid, (unsigned)s_jam_aps[idx].channel);
            }
        } else {
            snprintf(label, label_cap, "Activity");
            if(!s_jam_act_scanned) {
                snprintf(value, value_cap, "Scan (SEL)");
                *value_color = ui->th->accent_hi;
            } else if(s_jam_act_wide || s_jam_act_count == 0) {
                snprintf(value, value_cap, "Wide 0-79");
            } else {
                snprintf(value, value_cap, "Smart %uch", (unsigned)s_jam_act_count);
            }
        }
        break;
    case JAM_ITEM_STRAT:
        snprintf(label, label_cap, "Strategy");
        snprintf(value, value_cap, "%s", triada_nrf_jam_strategy_name(s_jam_strat));
        break;
    case JAM_ITEM_CH:
        snprintf(label, label_cap, "Fixed channel");
        snprintf(value, value_cap, "%u", (unsigned)s_jam_fixed_ch);
        break;
    case JAM_ITEM_PA: {
        static const char* const k_pa[4] = {"-18 dBm", "-12 dBm", "-6 dBm", "0 dBm"};
        snprintf(label, label_cap, "PA level");
        snprintf(value, value_cap, "%s", k_pa[s_jam_pa & 3u]);
        break;
    }
    case JAM_ITEM_RATE: {
        static const char* const k_rate[3] = {"1 Mbps", "2 Mbps", "250 kbps"};
        snprintf(label, label_cap, "Data rate");
        snprintf(value, value_cap, "%s", k_rate[s_jam_rate % 3u]);
        break;
    }
    case JAM_ITEM_DWELL: {
        snprintf(label, label_cap, "Dwell");
        uint32_t dw = k_jam_dwell[s_jam_dwell_idx % 5u];
        if(dw == 0) snprintf(value, value_cap, "max speed");
        else snprintf(value, value_cap, "%lu us", (unsigned long)dw);
        break;
    }
    case JAM_ITEM_RAND:
        snprintf(label, label_cap, "Random hop");
        snprintf(value, value_cap, "%s", s_jam_rand ? "yes" : "no");
        break;
    case JAM_ITEM_BURST:
        snprintf(label, label_cap, "Burst / ch");
        snprintf(value, value_cap, "%u", (unsigned)k_jam_burst[s_jam_burst_idx % 6u]);
        break;
    case JAM_ITEM_RUN:
        snprintf(label, label_cap, "Jammer");
        if(s_jam_active) {
            snprintf(value, value_cap, "STOP");
            *value_color = ui->th->red;
        } else {
            snprintf(value, value_cap, "START");
            *value_color = ui->th->green;
        }
        break;
    case JAM_ITEM_STATUS:
        snprintf(label, label_cap, "Status");
        if(s_jam_active) {
            uint32_t khops = s_jam_hops_per_s / 100u;
            snprintf(value, value_cap, "%lu.%luk h/s  ch %u", (unsigned long)(khops / 10u),
                     (unsigned long)(khops % 10u),
                     (unsigned)triada_nrf_jam_current_channel(&s_nrf));
        } else {
            snprintf(value, value_cap, "idle");
        }
        break;
    default:
        label[0] = '\0';
        break;
    }
}

static void nrf_jammer_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_jam_list, nrf_jammer_row, ui);
}

static const TriadaScreenOps k_nrf_jammer_ops = {
    .name = "nrf24-jammer",
    .enter = nrf_jammer_enter,
    .exit = nrf_jammer_exit,
    .input = nrf_jammer_input,
    .draw = nrf_jammer_draw,
    .tick = nrf_jammer_tick,
};

static TriadaScreen k_nrf_jammer = {
    .ops = &k_nrf_jammer_ops,
    .title = "nRF24 jammer",
    .hints = "SEL change/run   LEFT/RIGHT +/-   hold UP back",
};

static TriadaScreen* nrf_jammer_screen(void) {
    return &k_nrf_jammer;
}

/* ------------------------------------------------------------------------- */
/* BLE spam through nRF24                                                    */
/* ------------------------------------------------------------------------- */

enum { NRF_SPAM_APPLE = 0, NRF_SPAM_SAMSUNG, NRF_SPAM_GOOGLE, NRF_SPAM_MICROSOFT, NRF_SPAM_RANDOM, NRF_SPAM_STOP, NRF_SPAM_ITEMS };

static const triada_nrf_blespam_mode_t k_nrf_spam_modes[5] = {
    TRIADA_NRF_BLESPAM_APPLE,
    TRIADA_NRF_BLESPAM_SAMSUNG,
    TRIADA_NRF_BLESPAM_GOOGLE,
    TRIADA_NRF_BLESPAM_MICROSOFT,
    TRIADA_NRF_BLESPAM_RANDOM,
};

static TriadaList s_spam_list;
static int s_spam_active = -1;
static uint32_t s_spam_last_ui_ms;
static uint32_t s_spam_last_hops;

static void nrf_spam_stop(void) {
    if(s_spam_active >= 0 && s_nrf_ready) triada_nrf_blespam_stop(&s_nrf);
    s_spam_active = -1;
}

static void nrf_spam_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    nrf_ensure();
    nrf_spam_stop();
    ui_list_init(&s_spam_list, NRF_SPAM_ITEMS, apps_rows(ui));
}

static void nrf_spam_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    nrf_spam_stop();
    if(s_nrf_ready) triada_nrf24_power_down(&s_nrf);
}

static bool nrf_spam_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_spam_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_spam_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        if(!s_nrf_ready) {
            triada_ui_toast(ui, "nRF24 not detected");
            return true;
        }
        int sel = s_spam_list.sel;
        if(sel == NRF_SPAM_STOP || sel == s_spam_active) {
            nrf_spam_stop();
            triada_ui_toast(ui, "BLE spam stopped");
            ui->dirty = true;
            return true;
        }
        triada_nrf_blespam_stop(&s_nrf);
        if(triada_nrf_blespam_start(&s_nrf, k_nrf_spam_modes[sel])) {
            s_spam_active = sel;
            s_spam_last_ui_ms = ui_millis(ui);
            s_spam_last_hops = 0;
        } else {
            s_spam_active = -1;
            triada_ui_toast(ui, "BLE spam start failed");
        }
        ui->dirty = true;
        return true;
    }
    return false;
}

static bool nrf_spam_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    if(s_spam_active < 0 || !s_nrf_ready) return false;
    triada_board_spi_lock();
    triada_nrf_blespam_step(&s_nrf, 5000);
    triada_board_spi_unlock();
    if((now_ms - s_spam_last_ui_ms) >= 500u) {
        s_spam_last_ui_ms = now_ms;
        s_spam_last_hops = 1;
        return true;
    }
    return false;
}

static void nrf_spam_row(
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
    if(index < 5) {
        snprintf(label, label_cap, "%s", triada_nrf_blespam_mode_name(k_nrf_spam_modes[index]));
        if(index == s_spam_active) {
            snprintf(value, value_cap, "RUN");
            *value_color = ui->th->green;
        } else {
            value[0] = '\0';
        }
    } else {
        snprintf(label, label_cap, "Stop");
        value[0] = '\0';
    }
}

static void nrf_spam_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_spam_list, nrf_spam_row, ui);
}

static const TriadaScreenOps k_nrf_spam_ops = {
    .name = "nrf24-blespam",
    .enter = nrf_spam_enter,
    .exit = nrf_spam_exit,
    .input = nrf_spam_input,
    .draw = nrf_spam_draw,
    .tick = nrf_spam_tick,
};

static TriadaScreen k_nrf_spam = {
    .ops = &k_nrf_spam_ops,
    .title = "nRF24 BLE spam",
    .hints = "UP/DW move   SEL start/stop   hold UP back",
};

static TriadaScreen* nrf_blespam_screen(void) {
    return &k_nrf_spam;
}

/* ------------------------------------------------------------------------- */
/* Raw ESB sniffer: ring of captured packets + hex detail                    */
/* ------------------------------------------------------------------------- */

#define NRF_SNIFF_RING 24

static triada_nrf_esb_packet_t s_sn_ring[NRF_SNIFF_RING];
static int s_sn_head;
static int s_sn_count;
static TriadaList s_sn_list;
static bool s_sn_running;
static uint32_t s_sn_last_ui;
static triada_nrf_esb_packet_t s_sn_sel_pkt;
static char s_sn_title[40];

static const triada_nrf_esb_packet_t* sn_pkt_at(int index) {
    if(index < 0 || index >= s_sn_count) return NULL;
    int pos = (s_sn_head - 1 - index + NRF_SNIFF_RING * 2) % NRF_SNIFF_RING;
    return &s_sn_ring[pos];
}

static TriadaScreen* nrf_sn_detail_screen(void);

static void nrf_sn_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    nrf_ensure();
    s_sn_head = 0;
    s_sn_count = 0;
    ui_list_init(&s_sn_list, 0, 6);
    s_sn_last_ui = 0;
    s_sn_running = s_nrf_ready && triada_nrf_sniff_start(&s_nrf);
    if(!s_sn_running && s_nrf_ready) triada_ui_toast(ui, "Sniffer start failed");
    ui->dirty = true;
}

static void nrf_sn_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    if(s_sn_running) {
        triada_nrf_sniff_stop(&s_nrf);
        s_sn_running = false;
    }
    if(s_nrf_ready) triada_nrf24_power_down(&s_nrf);
}

static bool nrf_sn_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    if(!s_sn_running || !s_nrf_ready) return false;
    triada_nrf_esb_packet_t pkt;
    bool got = false;
    bool dirty = false;
    /* drain up to 4 packets per tick so bursts do not stall the UI */
    for(int i = 0; i < 4; i++) {
        if(!triada_nrf_sniff_poll(&s_nrf, &pkt, 1500)) break;
        s_sn_ring[s_sn_head] = pkt;
        s_sn_head = (s_sn_head + 1) % NRF_SNIFF_RING;
        if(s_sn_count < NRF_SNIFF_RING) s_sn_count++;
        got = true;
        dirty = true;
    }
    if(got) {
        s_sn_list.count = s_sn_count;
        ui_list_fix(&s_sn_list);
    }
    if(dirty || (now_ms - s_sn_last_ui) >= 300u) {
        s_sn_last_ui = now_ms;
        return true;
    }
    return false;
}

static bool nrf_sn_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_sn_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_sn_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        const triada_nrf_esb_packet_t* p = sn_pkt_at(s_sn_list.sel);
        if(!p) return true;
        s_sn_sel_pkt = *p;
        snprintf(s_sn_title, sizeof(s_sn_title), "ch %u  len %u", (unsigned)p->channel,
                 (unsigned)p->length);
        ui_push(ui, nrf_sn_detail_screen(), +1);
        return true;
    }
    return false;
}

static void nrf_sn_row(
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
    const triada_nrf_esb_packet_t* p = sn_pkt_at(index);
    if(!p) return;
    snprintf(label, label_cap, "ch %u  len %u  %02X:%02X:%02X", (unsigned)p->channel,
             (unsigned)p->length, p->address[0], p->address[1], p->address[2]);
    if(p->length >= 2) snprintf(value, value_cap, "%02X %02X", p->payload[0], p->payload[1]);
    else if(p->length == 1) snprintf(value, value_cap, "%02X", p->payload[0]);
    else value[0] = '\0';
    *value_color = ui->th->accent_hi;
}

static void nrf_sn_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(!s_nrf_ready) {
        const char* msg = "nRF24 not detected";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(msg, th->font_text)) / 2, r.y + r.h / 2 - 8,
                 msg, th->font_text, th->red);
        return;
    }
    char head[48];
    snprintf(head, sizeof(head), "%s  packets %d", s_sn_running ? "Sniffing ESB..." : "Paused",
             s_sn_count);
    gfx_text_clip(c, 8, r.y + 3, TRIADA_SCREEN_W - 16, head, th->font_text, th->accent_hi);
    if(s_sn_count == 0) {
        const char* msg = "Waiting for ESB traffic...";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(msg, th->font_text)) / 2, r.y + 64, msg,
                 th->font_text, th->dim);
        return;
    }
    TriadaRect lr = r;
    lr.y += 18;
    lr.h -= 18;
    ui_list_draw(c, th, lr, &s_sn_list, nrf_sn_row, ui);
}

static const TriadaScreenOps k_nrf_sn_ops = {
    .name = "nrf24-sniffer",
    .enter = nrf_sn_enter,
    .exit = nrf_sn_exit,
    .input = nrf_sn_input,
    .draw = nrf_sn_draw,
    .tick = nrf_sn_tick,
};

static TriadaScreen k_nrf_sn = {
    .ops = &k_nrf_sn_ops,
    .title = "ESB sniffer",
    .hints = "UP/DW scroll   SEL packet   hold UP back",
};

static TriadaScreen* nrf_sniffer_screen(void) {
    return &k_nrf_sn;
}

/* ---- packet detail (hex dump) ---- */

static void nrf_sn_detail_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int x = 8, y = r.y + 4, w = TRIADA_SCREEN_W - 16, h = r.h - 8;
    gfx_fill_round_rect(c, x, y, w, h, th->radius, th->surface);
    gfx_round_frame(c, x, y, w, h, th->radius, th->border);
    const triada_nrf_esb_packet_t* p = &s_sn_sel_pkt;

    char line[48];
    snprintf(line, sizeof(line), "Addr %02X:%02X:%02X:%02X:%02X", p->address[0], p->address[1],
             p->address[2], p->address[3], p->address[4]);
    gfx_text(c, x + 10, y + 8, line, th->font_text, th->accent_hi);
    snprintf(line, sizeof(line), "ch %u  len %u  crc %s", (unsigned)p->channel, (unsigned)p->length,
             p->crc_ok ? "ok" : "no");
    gfx_text(c, x + 10, y + 24, line, th->font_text, th->dim);

    int ty = y + 44;
    int len = p->length > 32 ? 32 : p->length;
    for(int off = 0; off < len && ty <= y + h - 14; off += 10) {
        char hex[40];
        int n = 0;
        for(int i = 0; i < 10 && off + i < len; i++) {
            n += snprintf(hex + n, sizeof(hex) - (size_t)n, "%02X ", p->payload[off + i]);
        }
        gfx_text(c, x + 12, ty, hex, th->font_text, th->text);
        ty += 16;
    }
}

static const TriadaScreenOps k_nrf_sn_detail_ops = {
    .name = "nrf24-sniffer-detail",
    .draw = nrf_sn_detail_draw,
};

static TriadaScreen k_nrf_sn_detail = {
    .ops = &k_nrf_sn_detail_ops,
    .title = "",
    .hints = "hold UP back",
};

static TriadaScreen* nrf_sn_detail_screen(void) {
    k_nrf_sn_detail.title = s_sn_title;
    return &k_nrf_sn_detail;
}

/* ------------------------------------------------------------------------- */
/* MouseJack: promiscuous ESB scan + HID injection                           */
/* ------------------------------------------------------------------------- */

#define NRF_MJ_MAX_TARGETS 16
#define NRF_MJ_ROWS 6

static triada_nrf_mj_target_t s_mj_targets[NRF_MJ_MAX_TARGETS];
static size_t s_mj_count;
static TriadaList s_mj_list;
static uint32_t s_mj_last_ui_ms;
static bool s_mj_scanning;
static int s_mj_sel;
static char s_mj_attack_title[40];

static void nrf_mj_format_addr(const uint8_t addr[5], char* out, size_t cap) {
    snprintf(out, cap, "%02X:%02X:%02X:%02X:%02X", addr[0], addr[1], addr[2], addr[3], addr[4]);
}

static TriadaScreen* nrf_mj_attack_screen(void);

static void nrf_mj_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    nrf_ensure();
    s_mj_count = 0;
    memset(s_mj_targets, 0, sizeof(s_mj_targets));
    ui_list_init(&s_mj_list, 0, NRF_MJ_ROWS);
    s_mj_last_ui_ms = 0;
    s_mj_scanning = s_nrf_ready && triada_nrf_sniff_start(&s_nrf);
    if(!s_mj_scanning && s_nrf_ready) triada_ui_toast(ui, "Sniffer start failed");
    ui->dirty = true;
}

static void nrf_mj_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    if(s_mj_scanning) {
        triada_nrf_sniff_stop(&s_nrf);
        s_mj_scanning = false;
    }
    if(s_nrf_ready) triada_nrf24_power_down(&s_nrf);
}

static bool nrf_mj_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    if(!s_mj_scanning || !s_nrf_ready) return false;
    bool added = triada_nrf_mj_scan_poll(
        &s_nrf, s_mj_targets, NRF_MJ_MAX_TARGETS, &s_mj_count, 3000);
    s_mj_list.count = (int)s_mj_count;
    ui_list_fix(&s_mj_list);
    if(added || (now_ms - s_mj_last_ui_ms) >= 250u) {
        s_mj_last_ui_ms = now_ms;
        return true;
    }
    return false;
}

static bool nrf_mj_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_mj_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_mj_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        if(s_mj_count == 0) return true;
        s_mj_sel = s_mj_list.sel;
        const triada_nrf_mj_target_t* t = &s_mj_targets[s_mj_sel];
        char a[24];
        nrf_mj_format_addr(t->address, a, sizeof(a));
        snprintf(s_mj_attack_title, sizeof(s_mj_attack_title), "%s %s", triada_nrf_mj_type_name(t->type), a);
        ui_push(ui, nrf_mj_attack_screen(), +1);
        return true;
    }
    return false;
}

static void nrf_mj_row(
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
    if(index < 0 || index >= (int)s_mj_count) return;
    const triada_nrf_mj_target_t* t = &s_mj_targets[index];
    char a[24];
    nrf_mj_format_addr(t->address, a, sizeof(a));
    snprintf(label, label_cap, "[%s] %s", triada_nrf_mj_type_name(t->type), a);
    snprintf(value, value_cap, "ch%u x%u", (unsigned)t->channel, (unsigned)t->hits);
    if(t->type == TRIADA_NRF_MJ_MS_CRYPT) *value_color = ui->th->yellow;
    else if(t->type == TRIADA_NRF_MJ_LOGITECH) *value_color = ui->th->accent_hi;
    else *value_color = ui->th->green;
}

static void nrf_mj_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int y0 = r.y + 3;
    if(!s_nrf_ready) {
        const char* msg = "nRF24 not detected";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(msg, th->font_text)) / 2, r.y + r.h / 2 - 8,
                 msg, th->font_text, th->red);
        return;
    }
    char head[48];
    snprintf(head, sizeof(head), "%s  targets %u", s_mj_scanning ? "Sniffing ESB..." : "Paused",
             (unsigned)s_mj_count);
    gfx_text_clip(c, 8, y0, TRIADA_SCREEN_W - 16, head, th->font_text, th->accent_hi);
    if(s_mj_count == 0 && !s_mj_scanning) {
        const char* msg = "Sniffer is not running";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(msg, th->font_text)) / 2, r.y + r.h / 2,
                 msg, th->font_text, th->dim);
        return;
    }
    if(s_mj_count == 0) {
        const char* msg = "Use a wireless mouse or keyboard...";
        int w = gfx_text_width(msg, th->font_text);
        gfx_text(c, (TRIADA_SCREEN_W - w) / 2, r.y + 64, msg, th->font_text, th->dim);
        return;
    }
    TriadaRect lr = r;
    lr.y += 18;
    lr.h -= 18;
    ui_list_draw(c, th, lr, &s_mj_list, nrf_mj_row, ui);
}

static const TriadaScreenOps k_nrf_mj_ops = {
    .name = "nrf24-mousejack",
    .enter = nrf_mj_enter,
    .exit = nrf_mj_exit,
    .input = nrf_mj_input,
    .draw = nrf_mj_draw,
    .tick = nrf_mj_tick,
};

static TriadaScreen k_nrf_mj = {
    .ops = &k_nrf_mj_ops,
    .title = "MouseJack scan",
    .hints = "UP/DW select   SEL attack   hold UP back",
};

static TriadaScreen* nrf_mj_screen(void) {
    return &k_nrf_mj;
}

/* ---- attack screen ---- */

static void nrf_mj_attack_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    if(s_mj_scanning) {
        triada_nrf_sniff_stop(&s_nrf);
        s_mj_scanning = false;
    }
    ui->dirty = true;
}

static void nrf_mj_attack_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    /* leave TX mode and resume promiscuous sniffing for the scan screen below */
    if(s_nrf_ready) {
        triada_nrf_sniff_stop(&s_nrf);
        s_mj_scanning = triada_nrf_sniff_start(&s_nrf);
    }
}

static void nrf_mj_inject_done(TriadaUi* ui, const char* text, void* ctx) {
    (void)ctx;
    if(!text || !text[0]) {
        triada_ui_toast(ui, "Empty text");
        return;
    }
    if(!s_nrf_ready) {
        triada_ui_toast(ui, "nRF24 not detected");
        return;
    }
    if(s_mj_sel < 0 || s_mj_sel >= (int)s_mj_count) return;
    bool ok = triada_nrf_mj_inject_text(&s_nrf, &s_mj_targets[s_mj_sel], text);
    triada_ui_toast(ui, ok ? "HID text sent" : "Injection failed");
    ui->dirty = true;
}

static bool nrf_mj_attack_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        ui_text_input(ui, "Text to inject (HID)", "", false, 64, nrf_mj_inject_done, NULL);
        return true;
    }
    return false;
}

static void nrf_mj_attack_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int x = 10, y = r.y + 6, w = TRIADA_SCREEN_W - 20, h = r.h - 12;
    gfx_fill_round_rect(c, x, y, w, h, th->radius, th->surface);
    gfx_round_frame(c, x, y, w, h, th->radius, th->border);
    if(s_mj_sel < 0 || s_mj_sel >= (int)s_mj_count) return;
    const triada_nrf_mj_target_t* t = &s_mj_targets[s_mj_sel];
    char a[24];
    nrf_mj_format_addr(t->address, a, sizeof(a));
    char buf[48];

    gfx_text(c, x + 12, y + 10, "Target", th->font_text, th->dim);
    gfx_text(c, x + 14, y + 28, a, th->font_title, th->accent_hi);
    gfx_hline(c, x + 12, y + 54, w - 24, th->border);
    int ty = y + 62;
    snprintf(buf, sizeof(buf), "%s%s", triada_nrf_mj_type_name(t->type),
             t->type == TRIADA_NRF_MJ_MS_CRYPT ? "  (encrypted payload)" : "");
    gfx_text(c, x + 14, ty, "Device", th->font_text, th->dim);
    gfx_text(c, x + 88, ty, buf, th->font_text, th->text);
    ty += 17;
    snprintf(buf, sizeof(buf), "channel %u   hits %u", (unsigned)t->channel, (unsigned)t->hits);
    gfx_text(c, x + 14, ty, "RF", th->font_text, th->dim);
    gfx_text(c, x + 88, ty, buf, th->font_text, th->text);
    ty += 17;
    gfx_text(c, x + 14, ty, "SEL  type text to inject", th->font_text,
             t->type == TRIADA_NRF_MJ_MS_CRYPT ? th->yellow : th->accent_hi);
}

static const TriadaScreenOps k_nrf_mj_attack_ops = {
    .name = "nrf24-mousejack-attack",
    .enter = nrf_mj_attack_enter,
    .exit = nrf_mj_attack_exit,
    .input = nrf_mj_attack_input,
    .draw = nrf_mj_attack_draw,
};

static TriadaScreen k_nrf_mj_attack = {
    .ops = &k_nrf_mj_attack_ops,
    .title = "",
    .hints = "SEL inject text   hold UP back",
};

static TriadaScreen* nrf_mj_attack_screen(void) {
    k_nrf_mj_attack.title = s_mj_attack_title;
    return &k_nrf_mj_attack;
}

/* ------------------------------------------------------------------------- */
/* Chip diagnostic page                                                      */
/* ------------------------------------------------------------------------- */

static char s_diag[160];

static void nrf_diag_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    if(nrf_ensure()) {
        triada_nrf24_diag(&s_nrf, s_diag, sizeof(s_diag));
    } else {
        snprintf(s_diag, sizeof(s_diag), "nRF24 not detected on SPI2 (CSN GPIO10, CE GPIO3)");
    }
    ui->dirty = true;
}

static void nrf_diag_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int x = 8, y = r.y + 4, w = TRIADA_SCREEN_W - 16, h = r.h - 8;
    gfx_fill_round_rect(c, x, y, w, h, th->radius, th->surface);
    gfx_round_frame(c, x, y, w, h, th->radius, th->border);

    const int maxw = w - 20;
    int ty = y + 10;
    const char* p = s_diag;
    while(*p && ty < y + h - 14) {
        int n = 0;
        while(p[n] && p[n] != '\n' && p[n] != ' ') n++;
        /* greedily take as many characters as fit the card width */
        int len = 0;
        while(p[len] && p[len] != '\n') {
            char tmp[80];
            int l = len + 1;
            if(l >= (int)sizeof(tmp)) l = (int)sizeof(tmp) - 1;
            memcpy(tmp, p, (size_t)l);
            tmp[l] = '\0';
            if(gfx_text_width(tmp, th->font_text) > maxw) break;
            len++;
        }
        if(len == 0) break;
        char line[80];
        if(len >= (int)sizeof(line)) len = (int)sizeof(line) - 1;
        memcpy(line, p, (size_t)len);
        line[len] = '\0';
        gfx_text(c, x + 10, ty, line, th->font_text, th->text);
        ty += 16;
        p += len;
        while(*p == ' ' || *p == '\n') p++;
    }
}

static const TriadaScreenOps k_nrf_diag_ops = {
    .name = "nrf24-diag",
    .enter = nrf_diag_enter,
    .draw = nrf_diag_draw,
};

static TriadaScreen k_nrf_diag = {
    .ops = &k_nrf_diag_ops,
    .title = "nRF24 status",
    .hints = "hold UP back",
};

static TriadaScreen* nrf_diag_screen(void) {
    return &k_nrf_diag;
}

/* ------------------------------------------------------------------------- */
/* Factory                                                                   */
/* ------------------------------------------------------------------------- */

TriadaScreen* app_nrf24_screen(void) {
    return &k_nrf_menu;
}
