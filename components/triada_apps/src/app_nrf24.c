/* 2.4 GHz app (nRF24L01+): RPD spectrum (125 channels), jammer presets,
 * BLE advertising spam over nRF24 and a register diagnostic page. */

#include "apps_internal.h"

#include <stdio.h>
#include <string.h>

#include "triada_board.h"
#include "triada_nrf24.h"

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

enum { NRF_ITEM_SPECTRUM = 0, NRF_ITEM_JAMMER, NRF_ITEM_BLESPAM, NRF_ITEM_DIAG, NRF_ITEM_COUNT };

static TriadaList s_menu_list;

static TriadaScreen* nrf_spectrum_screen(void);
static TriadaScreen* nrf_jammer_screen(void);
static TriadaScreen* nrf_blespam_screen(void);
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
/* Jammer                                                                    */
/* ------------------------------------------------------------------------- */

enum { JAM_ITEM_PRESET = 0, JAM_ITEM_STRAT, JAM_ITEM_CH, JAM_ITEM_RUN, JAM_ITEM_STATUS, JAM_ITEM_COUNT };

static TriadaList s_jam_list;
static triada_nrf_jam_preset_t s_jam_preset = TRIADA_NRF_JAM_BT_CLASSIC;
static triada_nrf_jam_strategy_t s_jam_strat = TRIADA_NRF_STRAT_AUTO;
static uint8_t s_jam_fixed_ch = 40;
static bool s_jam_active;
static uint32_t s_jam_start_ms;
static uint32_t s_jam_last_ui_ms;
static uint32_t s_jam_last_hops;
static uint32_t s_jam_hops_per_s;

static void nrf_jam_start(TriadaUi* ui) {
    triada_nrf_jam_cfg_t cfg;
    triada_nrf_jam_defaults(&cfg, s_jam_preset);
    cfg.strategy = s_jam_strat;
    cfg.fixed_ch = s_jam_fixed_ch;
    if(!triada_nrf_jam_start(&s_nrf, &cfg)) {
        triada_ui_toast(ui, "Jammer start failed");
        return;
    }
    s_jam_active = true;
    s_jam_start_ms = ui_millis(ui);
    s_jam_last_ui_ms = s_jam_start_ms;
    s_jam_last_hops = 0;
    s_jam_hops_per_s = 0;
}

static void nrf_jam_stop(void) {
    if(!s_jam_active) return;
    triada_nrf_jam_stop(&s_nrf);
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
    if(sel == JAM_ITEM_PRESET) {
        int p = ((int)s_jam_preset + delta) % (int)TRIADA_NRF_JAM_PRESET_COUNT;
        if(p < 0) p += (int)TRIADA_NRF_JAM_PRESET_COUNT;
        s_jam_preset = (triada_nrf_jam_preset_t)p;
    } else if(sel == JAM_ITEM_STRAT) {
        int st = ((int)s_jam_strat + delta) % JAM_STRAT_COUNT;
        if(st < 0) st += JAM_STRAT_COUNT;
        s_jam_strat = (triada_nrf_jam_strategy_t)st;
    } else if(sel == JAM_ITEM_CH) {
        int ch = (int)s_jam_fixed_ch + delta;
        if(ch < 0) ch = 84;
        if(ch > 84) ch = 0;
        s_jam_fixed_ch = (uint8_t)ch;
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
    case JAM_ITEM_PRESET:
        snprintf(label, label_cap, "Preset");
        snprintf(value, value_cap, "%s", triada_nrf_jam_preset_name(s_jam_preset));
        break;
    case JAM_ITEM_STRAT:
        snprintf(label, label_cap, "Strategy");
        snprintf(value, value_cap, "%s", triada_nrf_jam_strategy_name(s_jam_strat));
        break;
    case JAM_ITEM_CH:
        snprintf(label, label_cap, "Fixed channel");
        snprintf(value, value_cap, "%u", (unsigned)s_jam_fixed_ch);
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
