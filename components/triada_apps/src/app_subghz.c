/* Sub-GHz app (CC1101): switchable-band RSSI spectrum, raw OOK record and
 * replay with configurable repeats, Flipper .sub files from /ext/subghz. */

#include "apps_internal.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "triada_board.h"
#include "triada_subghz.h"

#define SG_SPEC_POINTS 64
#define SG_DIR "/sdcard/subghz"
#define SG_REC_MAX 512
#define SG_SUB_MAX_FILES 32
#define SG_SUB_FILE_MAX 65536
#define SG_REPEAT_CHOICES 5

static triada_subghz_t s_dev;
static bool s_dev_inited;
static bool s_dev_ready;

static bool sg_spi_lock_cb(void* ctx) {
    (void)ctx;
    triada_board_spi_lock();
    return true;
}

static void sg_spi_unlock_cb(void* ctx) {
    (void)ctx;
    triada_board_spi_unlock();
}

static bool sg_ensure(void) {
    if(s_dev_inited) return s_dev_ready;
    s_dev_inited = true;
    triada_subghz_transport_t t = {
        .ctx = NULL,
        .spi_txrx = triada_board_cc1101_spi_txrx,
        .delay_us = triada_board_delay_us,
        .spi_lock = sg_spi_lock_cb,
        .spi_unlock = sg_spi_unlock_cb,
    };
    if(!triada_subghz_init(&s_dev, &t)) return false;
    if(!triada_subghz_esp_attach(&s_dev, -1)) return false;
    if(!triada_subghz_probe(&s_dev)) return false;
    triada_subghz_set_preset(&s_dev, TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC);
    triada_subghz_set_band(&s_dev, TRIADA_SUBGHZ_BAND_433);
    s_dev_ready = true;
    return true;
}

static const uint8_t k_repeat_choices[SG_REPEAT_CHOICES] = {1, 2, 3, 5, 10};
static uint8_t s_repeat_idx = 2;
static triada_subghz_band_t s_band = TRIADA_SUBGHZ_BAND_433;

static uint8_t sg_repeats(void) {
    return k_repeat_choices[s_repeat_idx % SG_REPEAT_CHOICES];
}

static triada_subghz_band_t sg_band_cycle(int delta) {
    int b = ((int)s_band + delta) % (int)TRIADA_SUBGHZ_BAND_COUNT;
    if(b < 0) b += (int)TRIADA_SUBGHZ_BAND_COUNT;
    return (triada_subghz_band_t)b;
}

static uint32_t sg_band_freq(triada_subghz_band_t band) {
    uint32_t c = triada_subghz_band_center_hz(band);
    return c ? c : 433920000u;
}

static uint32_t s_custom_freq_hz; /* 0 = band default */

static uint32_t sg_effective_freq(void) {
    return s_custom_freq_hz ? s_custom_freq_hz : sg_band_freq(s_band);
}

/* ------------------------------------------------------------------------- */
/* Replay helpers                                                            */
/* ------------------------------------------------------------------------- */

/* Replay a parsed or RAW signal. RAW lists whose first level is high get a
 * 1 us LOW prefix (the replay list always starts at LOW); static protocols
 * (Princeton, CAME, Nice FLO, GateTX, Linear) are turned into one on-air
 * frame by triada_subghz_signal_build() and repeated `repeats` times. */
static bool sg_replay_signal(triada_subghz_signal_t* sig, uint8_t repeats) {
    if(!sig || repeats == 0) return false;
    uint32_t freq = sig->frequency ? sig->frequency : sg_band_freq(s_band);
    if(sig->raw) {
        if(!sig->raw_data || sig->raw_count == 0) return false;
        if(sig->raw_first_level == 0) {
            return triada_subghz_replay(&s_dev, sig->raw_data, sig->raw_count, freq, repeats);
        }
        uint16_t* tmp = (uint16_t*)malloc((sig->raw_count + 1) * sizeof(uint16_t));
        if(!tmp) return false;
        tmp[0] = 1;
        memcpy(tmp + 1, sig->raw_data, sig->raw_count * sizeof(uint16_t));
        bool ok = triada_subghz_replay(&s_dev, tmp, sig->raw_count + 1, freq, repeats);
        free(tmp);
        return ok;
    }
    uint16_t frame[96];
    size_t n = triada_subghz_signal_build(sig, frame, 96);
    if(n == 0) return false;
    return triada_subghz_replay(&s_dev, frame, n, freq, repeats);
}

/* ------------------------------------------------------------------------- */
/* Root menu                                                                 */
/* ------------------------------------------------------------------------- */

enum {
    SG_ITEM_SPECTRUM = 0,
    SG_ITEM_SPECTROGRAM,
    SG_ITEM_READ,
    SG_ITEM_ANALYZER,
    SG_ITEM_BRUTE,
    SG_ITEM_FREQ,
    SG_ITEM_FILES,
    SG_ITEM_DIAG,
    SG_ITEM_COUNT
};

static TriadaList s_menu_list;

static TriadaScreen* sg_spectrum_screen(void);
static TriadaScreen* sg_ms_screen(void);
static TriadaScreen* sg_read_screen(void);
static TriadaScreen* sg_analyzer_screen(void);
static TriadaScreen* sg_brute_screen(void);
static TriadaScreen* sg_freq_screen(void);
static TriadaScreen* sg_files_screen(void);
static TriadaScreen* sg_diag_screen(void);

static void sg_menu_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    sg_ensure();
    ui_list_init(&s_menu_list, SG_ITEM_COUNT, apps_rows(ui));
}

static bool sg_menu_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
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
        if(!sg_ensure()) {
            triada_ui_toast(ui, "CC1101 not detected");
            return true;
        }
        switch((int)s_menu_list.sel) {
        case SG_ITEM_SPECTRUM:
            ui_push(ui, sg_spectrum_screen(), +1);
            break;
        case SG_ITEM_SPECTROGRAM:
            ui_push(ui, sg_ms_screen(), +1);
            break;
        case SG_ITEM_READ:
            ui_push(ui, sg_read_screen(), +1);
            break;
        case SG_ITEM_ANALYZER:
            ui_push(ui, sg_analyzer_screen(), +1);
            break;
        case SG_ITEM_BRUTE:
            ui_push(ui, sg_brute_screen(), +1);
            break;
        case SG_ITEM_FREQ:
            ui_push(ui, sg_freq_screen(), +1);
            break;
        case SG_ITEM_FILES:
            ui_push(ui, sg_files_screen(), +1);
            break;
        default:
            ui_push(ui, sg_diag_screen(), +1);
            break;
        }
        return true;
    }
    return false;
}

static void sg_menu_row(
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
    case SG_ITEM_SPECTRUM:
        snprintf(label, label_cap, "Spectrum (RSSI)");
        value[0] = '\0';
        break;
    case SG_ITEM_SPECTROGRAM:
        snprintf(label, label_cap, "RF Spectrogram");
        value[0] = '\0';
        break;
    case SG_ITEM_READ:
        snprintf(label, label_cap, "Read / replay");
        value[0] = '\0';
        break;
    case SG_ITEM_ANALYZER:
        snprintf(label, label_cap, "Analyzer");
        value[0] = '\0';
        break;
    case SG_ITEM_BRUTE:
        snprintf(label, label_cap, "Brute force PWM");
        value[0] = '\0';
        break;
    case SG_ITEM_FREQ:
        snprintf(label, label_cap, "Frequency analyzer");
        value[0] = '\0';
        break;
    case SG_ITEM_FILES:
        snprintf(label, label_cap, "Flipper .sub files");
        value[0] = '\0';
        break;
    case SG_ITEM_DIAG:
        snprintf(label, label_cap, "Chip status");
        if(s_dev_ready) {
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

static void sg_menu_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_menu_list, sg_menu_row, ui);
}

static const TriadaScreenOps k_sg_menu_ops = {
    .name = "subghz-menu",
    .enter = sg_menu_enter,
    .input = sg_menu_input,
    .draw = sg_menu_draw,
};

static TriadaScreen k_sg_menu = {
    .ops = &k_sg_menu_ops,
    .title = "Sub-GHz",
    .hints = "UP/DW move   SEL open   hold UP back",
};

/* ------------------------------------------------------------------------- */
/* Spectrum: swept-RSSI bars around the active frequency (calibrated)        */
/* ------------------------------------------------------------------------- */

#define SG_SPEC_CHUNK 16

static int8_t s_spec_dbm[SG_SPEC_POINTS];
static int8_t s_spec_tmp[SG_SPEC_POINTS];
static float s_spec_hold[SG_SPEC_POINTS];
static int s_spec_done;
static int s_spec_peak_dbm;

static void sg_spec_window(uint32_t* lo, uint32_t* hi) {
    uint32_t center = sg_effective_freq();
    const uint32_t half = 1500000u;
    uint32_t a = center > half ? center - half : 290000000u;
    uint32_t b = center + half;
    if(a < 290000000u) a = 290000000u;
    if(b > 930000000u) b = 930000000u;
    *lo = a;
    *hi = b;
}

static void sg_spectrum_reset_state(void) {
    memset(s_spec_dbm, -100, sizeof(s_spec_dbm));
    memset(s_spec_tmp, -100, sizeof(s_spec_tmp));
    for(int i = 0; i < SG_SPEC_POINTS; i++) s_spec_hold[i] = 0.0f;
    s_spec_done = 0;
    s_spec_peak_dbm = -100;
}

static void sg_spectrum_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    sg_ensure();
    if(s_dev_ready) triada_subghz_spec_configure(&s_dev, false);
    sg_spectrum_reset_state();
    ui->dirty = true;
}

static void sg_spectrum_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    if(s_dev_ready) {
        triada_subghz_set_preset(&s_dev, TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC);
        triada_subghz_set_band(&s_dev, s_band);
    }
}

static bool sg_spectrum_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    (void)ui;
    (void)now_ms;
    if(!s_dev_ready) return false;
    uint32_t lo = 0, hi = 0;
    sg_spec_window(&lo, &hi);
    if(hi <= lo) return false;

    int chunk = 0;
    while(chunk < SG_SPEC_CHUNK && s_spec_done < SG_SPEC_POINTS) {
        int i = s_spec_done;
        uint32_t f = lo + (uint32_t)(((uint64_t)(hi - lo) * (uint64_t)i) / (SG_SPEC_POINTS - 1));
        int8_t dbm = -100;
        if(!triada_subghz_spec_measure(&s_dev, f, &dbm, NULL, 2000)) dbm = -100;
        s_spec_tmp[i] = dbm;
        s_spec_done++;
        chunk++;
    }
    if(s_spec_done < SG_SPEC_POINTS) return false;

    s_spec_done = 0;
    int peak = -100;
    for(int i = 0; i < SG_SPEC_POINTS; i++) {
        int8_t v = s_spec_tmp[i];
        s_spec_dbm[i] = v;
        if((int)v > peak) peak = (int)v;
        float f = ((float)v + 100.0f) / 70.0f; /* -100..-30 dBm -> 0..1 */
        if(f < 0.0f) f = 0.0f;
        if(f > 1.0f) f = 1.0f;
        if(f >= s_spec_hold[i]) s_spec_hold[i] = f;
        else s_spec_hold[i] += (f - s_spec_hold[i]) * 0.35f;
    }
    s_spec_peak_dbm = peak;
    return true;
}

static bool sg_spectrum_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(!s_dev_ready) return false;
    if(ev != TRIADA_KEY_SHORT) return false;
    if(key == TRIADA_KEY_LEFT) {
        s_band = sg_band_cycle(-1);
        s_custom_freq_hz = 0;
        sg_spectrum_reset_state();
        ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_RIGHT) {
        s_band = sg_band_cycle(+1);
        s_custom_freq_hz = 0;
        sg_spectrum_reset_state();
        ui->dirty = true;
        return true;
    }
    return false;
}

static void sg_spectrum_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(!s_dev_ready) {
        const char* msg = "CC1101 not detected";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(msg, th->font_text)) / 2, r.y + r.h / 2 - 8,
                 msg, th->font_text, th->red);
        return;
    }

    uint32_t lo = 0, hi = 0;
    sg_spec_window(&lo, &hi);
    const int x0 = 8, span = 304;
    const int top = r.y + 22;
    const int bottom = r.y + 102;

    char head[48];
    snprintf(head, sizeof(head), "%s  %.2f MHz", triada_subghz_band_name(s_band),
             (double)sg_effective_freq() / 1000000.0);
    gfx_text_clip(c, 8, r.y + 4, 230, head, th->font_text, th->accent_hi);
    const char* mode = "BARS";
    gfx_text(c, TRIADA_SCREEN_W - 8 - gfx_text_width(mode, th->font_text), r.y + 4, mode,
             th->font_text, th->dim);

    gfx_hline(c, x0 - 2, bottom + 1, span + 4, th->border);
    for(int i = 0; i < SG_SPEC_POINTS; i++) {
        int x = x0 + i * span / SG_SPEC_POINTS;
        int nx = x0 + (i + 1) * span / SG_SPEC_POINTS;
        int w = nx - x > 1 ? nx - x : 2;
        int h = 2 + (int)(s_spec_hold[i] * (float)(bottom - top) + 0.5f);
        uint16_t col = th->border;
        if(s_spec_hold[i] > 0.85f) col = th->accent_hi;
        else if(s_spec_hold[i] > 0.55f) col = th->accent;
        else if(s_spec_hold[i] > 0.2f) col = th->accent_lo;
        gfx_fill_rect(c, x, bottom - h, w, h, col);
    }

    char ltxt[24], rtxt[24], ptxt[24];
    snprintf(ltxt, sizeof(ltxt), "%.2f", (double)lo / 1000000.0);
    snprintf(rtxt, sizeof(rtxt), "%.2f MHz", (double)hi / 1000000.0);
    snprintf(ptxt, sizeof(ptxt), "peak %d dBm", s_spec_peak_dbm);
    gfx_text(c, x0, r.y + 111, ltxt, th->font_text, th->dim);
    gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(ptxt, th->font_text)) / 2, r.y + 111, ptxt,
             th->font_text, th->text);
    gfx_text(c, TRIADA_SCREEN_W - 8 - gfx_text_width(rtxt, th->font_text), r.y + 111, rtxt,
             th->font_text, th->dim);
}

static const TriadaScreenOps k_sg_spectrum_ops = {
    .name = "subghz-spectrum",
    .enter = sg_spectrum_enter,
    .exit = sg_spectrum_exit,
    .input = sg_spectrum_input,
    .draw = sg_spectrum_draw,
    .tick = sg_spectrum_tick,
};

static TriadaScreen k_sg_spectrum = {
    .ops = &k_sg_spectrum_ops,
    .title = "Sub-GHz spectrum",
    .hints = "LEFT/RIGHT band   hold UP back",
};

static TriadaScreen* sg_spectrum_screen(void) {
    return &k_sg_spectrum;
}

/* ------------------------------------------------------------------------- */
/* RF Spectrogram — ported from Momentum's subghz_spectrogram (worker + view) */
/* ------------------------------------------------------------------------- */

#define SG_MS_BINS 128
#define SG_MS_ROWS 108
#define SG_MS_TOP_Y 39
#define SG_MS_FOOTER_Y 147
#define SG_MS_CHUNK 16

typedef struct {
    const char* name;
    uint32_t start;
    uint32_t stop;
    bool narrow;
} sg_ms_band_t;

/* Same seven bands / RX filter bandwidths as Momentum's RF Spectrogram. */
static const sg_ms_band_t k_ms_bands[] = {
    {"315 WIDE", 300000000u, 348000000u, false},
    {"390 WIDE", 378000000u, 418000000u, false},
    {"433 WIDE", 418000000u, 464000000u, false},
    {"433 ISM", 433050000u, 434790000u, true},
    {"UHF WIDE", 779000000u, 928000000u, false},
    {"868 ISM", 863000000u, 870000000u, true},
    {"915 ISM", 902000000u, 928000000u, false},
};
#define SG_MS_BAND_COUNT ((int)(sizeof(k_ms_bands) / sizeof(k_ms_bands[0])))

static uint8_t s_ms_band_idx = 2; /* 433 WIDE */
static int8_t s_ms_hist[SG_MS_ROWS][SG_MS_BINS];
static int8_t s_ms_cur[SG_MS_BINS];
static int s_ms_head;
static int s_ms_done;
static bool s_ms_paused;
static bool s_ms_have_row;
static uint32_t s_ms_peak_hz;
static int8_t s_ms_peak_dbm;
static uint32_t s_ms_row_peak_hz;
static int8_t s_ms_row_peak_dbm;

static uint8_t sg_ms_lerp(uint8_t a, uint8_t b, uint8_t amount) {
    return (uint8_t)(a + (((int16_t)b - a) * amount) / 255);
}

/* Momentum's RF Spectrogram palette: RSSI -115..-35 dBm colour ramp. */
static uint16_t sg_ms_palette(int16_t rssi) {
    static const uint8_t stops[8][4] = {
        {0, 2, 4, 14},
        {42, 30, 12, 105},
        {86, 15, 45, 230},
        {126, 0, 214, 255},
        {164, 25, 235, 116},
        {198, 255, 235, 20},
        {226, 255, 70, 10},
        {255, 255, 245, 255},
    };
    int16_t n = (int16_t)(((rssi + 115) * 255) / 80);
    if(n < 0) n = 0;
    if(n > 255) n = 255;
    for(size_t i = 1; i < 8; i++) {
        if(n <= (int16_t)stops[i][0]) {
            uint8_t span = (uint8_t)(stops[i][0] - stops[i - 1][0]);
            uint8_t amt = span ? (uint8_t)(((n - stops[i - 1][0]) * 255) / span) : 0;
            return TRIADA_RGB565(sg_ms_lerp(stops[i - 1][1], stops[i][1], amt),
                                 sg_ms_lerp(stops[i - 1][2], stops[i][2], amt),
                                 sg_ms_lerp(stops[i - 1][3], stops[i][3], amt));
        }
    }
    return TRIADA_RGB565(255, 245, 255);
}

static void sg_ms_clear_hist(void) {
    for(int r = 0; r < SG_MS_ROWS; r++) {
        for(int b = 0; b < SG_MS_BINS; b++) s_ms_hist[r][b] = -127;
    }
    for(int b = 0; b < SG_MS_BINS; b++) s_ms_cur[b] = -127;
    s_ms_head = 0;
    s_ms_done = 0;
    s_ms_have_row = false;
    s_ms_row_peak_hz = k_ms_bands[s_ms_band_idx].start;
    s_ms_row_peak_dbm = -127;
    s_ms_peak_hz = 0;
    s_ms_peak_dbm = -127;
}

static void sg_ms_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    sg_ensure();
    s_ms_paused = false;
    sg_ms_clear_hist();
    if(s_dev_ready) triada_subghz_spec_configure(&s_dev, k_ms_bands[s_ms_band_idx].narrow);
    ui->dirty = true;
}

static void sg_ms_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    if(s_dev_ready) {
        triada_subghz_set_preset(&s_dev, TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC);
        triada_subghz_set_band(&s_dev, s_band);
    }
}

static void sg_ms_select_band(int delta) {
    int idx = ((int)s_ms_band_idx + delta) % SG_MS_BAND_COUNT;
    if(idx < 0) idx += SG_MS_BAND_COUNT;
    s_ms_band_idx = (uint8_t)idx;
    sg_ms_clear_hist();
    if(s_dev_ready) {
        triada_subghz_spec_configure(&s_dev, k_ms_bands[s_ms_band_idx].narrow);
    }
}

static bool sg_ms_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(ev != TRIADA_KEY_SHORT) return false;
    switch(key) {
    case TRIADA_KEY_LEFT:
    case TRIADA_KEY_UP:
        sg_ms_select_band(-1);
        ui->dirty = true;
        return true;
    case TRIADA_KEY_RIGHT:
    case TRIADA_KEY_DOWN:
        sg_ms_select_band(+1);
        ui->dirty = true;
        return true;
    case TRIADA_KEY_OK:
        s_ms_paused = !s_ms_paused;
        ui->dirty = true;
        return true;
    default:
        return false;
    }
}

static bool sg_ms_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    (void)ui;
    (void)now_ms;
    if(!s_dev_ready || s_ms_paused) return false;
    const sg_ms_band_t* b = &k_ms_bands[s_ms_band_idx];
    int chunk = 0;
    while(chunk < SG_MS_CHUNK && s_ms_done < SG_MS_BINS) {
        int i = s_ms_done;
        uint32_t f = b->start + (uint32_t)(((uint64_t)(b->stop - b->start) * (uint64_t)i) /
                                           (SG_MS_BINS - 1));
        int8_t dbm = -127;
        uint32_t af = f;
        if(!triada_subghz_spec_measure(&s_dev, f, &dbm, &af, 2000)) dbm = -127;
        s_ms_cur[i] = dbm;
        if(i == 0 || (int)dbm > (int)s_ms_row_peak_dbm) {
            s_ms_row_peak_dbm = dbm;
            s_ms_row_peak_hz = af;
        }
        s_ms_done++;
        chunk++;
    }
    if(s_ms_done < SG_MS_BINS) return false;
    memcpy(s_ms_hist[s_ms_head], s_ms_cur, SG_MS_BINS);
    s_ms_head = (s_ms_head + 1) % SG_MS_ROWS;
    s_ms_done = 0;
    s_ms_peak_hz = s_ms_row_peak_hz;
    s_ms_peak_dbm = s_ms_row_peak_dbm;
    s_ms_row_peak_dbm = -127;
    s_ms_row_peak_hz = b->start;
    s_ms_have_row = true;
    return true;
}

static void sg_ms_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    (void)ui;
    const uint16_t W = (uint16_t)TRIADA_SCREEN_W;
    const uint16_t dark = TRIADA_RGB565(3, 7, 19);
    const uint16_t header = TRIADA_RGB565(6, 20, 39);
    const uint16_t footer = TRIADA_RGB565(5, 14, 29);
    const uint16_t text = TRIADA_RGB565(224, 240, 255);
    const uint16_t cyan = TRIADA_RGB565(26, 229, 255);
    const uint16_t yellow = TRIADA_RGB565(255, 218, 45);
    const sg_ms_band_t* b = &k_ms_bands[s_ms_band_idx];

    gfx_fill_rect(c, 0, 0, (int)W, 170, dark);
    gfx_fill_rect(c, 0, 0, (int)W, SG_MS_TOP_Y - 1, header);
    gfx_fill_rect(c, 0, SG_MS_FOOTER_Y, (int)W, 170 - SG_MS_FOOTER_Y, footer);

    gfx_text(c, 8, 3, "RF SPECTROGRAM", TRIADA_FONT_SMALL, text);
    {
        int bw = gfx_text_width(b->name, TRIADA_FONT_SMALL);
        int px = (int)W - 8 - bw - 12;
        gfx_fill_round_rect(c, px, 1, bw + 12, 17, 4, cyan);
        gfx_text(c, px + 6, 2, b->name, TRIADA_FONT_SMALL, dark);
    }
    char line[48];
    if(s_ms_have_row) {
        snprintf(line, sizeof(line), "PEAK %lu.%03lu MHZ  %d DBM",
                 (unsigned long)(s_ms_peak_hz / 1000000u),
                 (unsigned long)((s_ms_peak_hz % 1000000u) / 1000u), (int)s_ms_peak_dbm);
    } else {
        snprintf(line, sizeof(line), "WAITING FOR FIRST SWEEP");
    }
    gfx_text(c, 8, 21, line, TRIADA_FONT_SMALL, text);
    if(s_ms_paused) {
        const char* pt = "PAUSED";
        gfx_text(c, (int)W - 8 - gfx_text_width(pt, TRIADA_FONT_SMALL), 21, pt, TRIADA_FONT_SMALL,
                 yellow);
    }

    for(int row = 0; row < SG_MS_ROWS; row++) {
        int idx = (s_ms_head - 1 - row + SG_MS_ROWS * 2) % SG_MS_ROWS;
        const int8_t* bins = s_ms_hist[idx];
        uint16_t* dst = &c->fb[(size_t)(SG_MS_TOP_Y + row) * (size_t)c->w];
        for(int x = 0; x < TRIADA_SCREEN_W; x++) {
            int bin = (x * SG_MS_BINS) / TRIADA_SCREEN_W;
            if(bin >= SG_MS_BINS) bin = SG_MS_BINS - 1;
            dst[x] = sg_ms_palette(bins[bin]);
        }
    }

    char fs[16], fe[16];
    snprintf(fs, sizeof(fs), "%lu.%03lu", (unsigned long)(b->start / 1000000u),
             (unsigned long)((b->start % 1000000u) / 1000u));
    snprintf(fe, sizeof(fe), "%lu.%03lu", (unsigned long)(b->stop / 1000000u),
             (unsigned long)((b->stop % 1000000u) / 1000u));
    gfx_text(c, 4, 150, fs, TRIADA_FONT_SMALL, text);
    gfx_text(c, (int)W - 4 - gfx_text_width(fe, TRIADA_FONT_SMALL), 150, fe, TRIADA_FONT_SMALL,
             text);
    for(int x = 0; x < 80; x++) {
        int16_t r = (int16_t)(-115 + (80 * x) / 79);
        gfx_fill_rect(c, (int)(W / 2) - 40 + x, 152, 1, 5, sg_ms_palette(r));
    }
}

static const TriadaScreenOps k_sg_ms_ops = {
    .name = "subghz-spectrogram",
    .enter = sg_ms_enter,
    .exit = sg_ms_exit,
    .input = sg_ms_input,
    .draw = sg_ms_draw,
    .tick = sg_ms_tick,
};

static TriadaScreen k_sg_ms = {
    .ops = &k_sg_ms_ops,
    .title = NULL, /* full-screen custom chrome like Momentum's RF Spectrogram */
    .hints = NULL,
};

static TriadaScreen* sg_ms_screen(void) {
    return &k_sg_ms;
}

/* ------------------------------------------------------------------------- */
/* Read / Replay                                                             */
/* ------------------------------------------------------------------------- */

enum {
    SG_READ_BAND = 0,
    SG_READ_RECORD,
    SG_READ_SIGNAL,
    SG_READ_REPEATS,
    SG_READ_REPLAY,
    SG_READ_SAVE,
    SG_READ_COUNT,
};

static bool sg_ends_sub(const char* s);

static TriadaList s_read_list;
static triada_subghz_signal_t s_cur; /* current signal: captured or loaded .sub */
static bool s_cur_valid;
static uint16_t s_rec_buf[SG_REC_MAX];
static size_t s_rec_count;
static bool s_recording;
static bool s_rec_ovf;
static uint32_t s_rec_poll_ms;
static uint32_t s_rec_ui_ms;
static uint32_t s_rec_freq;

static void sg_freq_done(TriadaUi* ui, const char* text, void* ctx) {
    (void)ctx;
    double mhz = 0.0;
    double scale = 0.1;
    bool dot = false;
    bool any = false;
    for(const char* p = text; p && *p; p++) {
        char c = *p;
        if(c == '.' && !dot) {
            dot = true;
            continue;
        }
        if(c < '0' || c > '9') continue;
        any = true;
        if(!dot) {
            mhz = mhz * 10.0 + (double)(c - '0');
        } else {
            mhz += (double)(c - '0') * scale;
            scale *= 0.1;
        }
    }
    if(!any || mhz < 290.0 || mhz > 930.0) {
        s_custom_freq_hz = 0;
        if(ui) {
            triada_ui_toast(ui, "Using band default");
            ui->dirty = true;
        }
        return;
    }
    s_custom_freq_hz = (uint32_t)(mhz * 1000000.0 + 0.5);
    if(ui) {
        char msg[40];
        snprintf(msg, sizeof(msg), "Freq %.3f MHz", (double)s_custom_freq_hz / 1000000.0);
        triada_ui_toast(ui, msg);
        ui->dirty = true;
    }
}

static void sg_freq_edit(TriadaUi* ui) {
    uint32_t cur = sg_effective_freq();
    char initial[16];
    snprintf(initial, sizeof(initial), "%.3f", (double)cur / 1000000.0);
    ui_text_input(ui, "Frequency (MHz)", initial, false, 10, sg_freq_done, NULL);
}

static void sg_cur_clear(void) {
    if(s_cur_valid) {
        triada_subghz_signal_free(&s_cur);
        s_cur_valid = false;
    }
}

static void sg_rec_stop(TriadaUi* ui) {
    if(!s_recording) return;
    triada_subghz_record_stop(&s_dev);
    s_recording = false;
    if(s_rec_count >= 8) {
        sg_cur_clear();
        triada_subghz_signal_init(&s_cur);
        s_cur.raw = true;
        snprintf(s_cur.protocol, sizeof(s_cur.protocol), "RAW");
        s_cur.frequency = s_rec_freq;
        s_cur.raw_data = (uint16_t*)malloc(s_rec_count * sizeof(uint16_t));
        if(s_cur.raw_data) {
            memcpy(s_cur.raw_data, s_rec_buf, s_rec_count * sizeof(uint16_t));
            s_cur.raw_count = s_rec_count;
            s_cur.raw_first_level = 0;
            s_cur_valid = true;
            char msg[48];
            snprintf(msg, sizeof(msg), "Captured %u timings", (unsigned)s_rec_count);
            if(ui) triada_ui_toast(ui, msg);
        }
    } else if(ui) {
        triada_ui_toast(ui, "Too short - try again");
    }
    s_rec_count = 0;
}

static void sg_read_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    sg_ensure();
    s_recording = false;
    s_rec_count = 0;
    s_rec_ovf = false;
    ui_list_init(&s_read_list, SG_READ_COUNT, apps_rows(ui));
}

static void sg_read_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    if(s_recording) {
        triada_subghz_record_stop(&s_dev);
        s_recording = false;
    }
}

static void sg_rec_start(TriadaUi* ui) {
    if(!s_dev_ready) {
        triada_ui_toast(ui, "CC1101 not detected");
        return;
    }
    s_rec_freq = sg_effective_freq();
    s_rec_count = 0;
    s_rec_ovf = false;
    s_rec_poll_ms = 0;
    s_rec_ui_ms = 0;
    if(!triada_subghz_record_start(&s_dev, s_rec_freq)) {
        triada_ui_toast(ui, "Record start failed");
        return;
    }
    s_recording = true;
}

static void sg_replay_current(TriadaUi* ui) {
    if(!s_dev_ready) {
        triada_ui_toast(ui, "CC1101 not detected");
        return;
    }
    if(!s_cur_valid) {
        triada_ui_toast(ui, "No signal: record or load .sub");
        return;
    }
    uint8_t rep = sg_repeats();
    bool ok = sg_replay_signal(&s_cur, rep);
    if(ok) {
        char msg[40];
        snprintf(msg, sizeof(msg), "Replayed x%u", (unsigned)rep);
        triada_ui_toast(ui, msg);
    } else {
        triada_ui_toast(ui, "Replay failed");
    }
}

static void sg_sanitize_name(char* dst, size_t cap, const char* src) {
    size_t j = 0;
    for(size_t i = 0; src[i] && j + 1 < cap; i++) {
        char c = src[i];
        if((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-' || c == '.')
            dst[j++] = c;
        else if(c == ' ') dst[j++] = '_';
    }
    dst[j] = '\0';
}

static void sg_save_done(TriadaUi* ui, const char* text, void* ctx) {
    (void)ctx;
    if(!s_cur_valid) return;
    if(!triada_board_sd_present()) {
        triada_ui_toast(ui, "No SD card");
        return;
    }
    char clean[32];
    sg_sanitize_name(clean, sizeof(clean), text);
    if(!clean[0]) snprintf(clean, sizeof(clean), "capture");
    char name[40];
    if(sg_ends_sub(clean)) snprintf(name, sizeof(name), "%s", clean);
    else snprintf(name, sizeof(name), "%s.sub", clean);

    mkdir(SG_DIR, 0777);
    char path[128];
    snprintf(path, sizeof(path), "%s/%.63s", SG_DIR, name);

    size_t len = triada_subghz_sub_serialize(&s_cur, NULL, 0);
    if(len == 0) {
        triada_ui_toast(ui, "Only RAW / Princeton can be saved");
        return;
    }
    char* buf = (char*)malloc(len + 1);
    if(!buf) {
        triada_ui_toast(ui, "Out of memory");
        return;
    }
    size_t w = triada_subghz_sub_serialize(&s_cur, buf, len + 1);
    FILE* f = (w > 0) ? fopen(path, "wb") : NULL;
    if(!f) {
        free(buf);
        triada_ui_toast(ui, "Cannot write SD");
        return;
    }
    fwrite(buf, 1, w, f);
    fclose(f);
    free(buf);
    char msg[48];
    snprintf(msg, sizeof(msg), "Saved %.30s", name);
    triada_ui_toast(ui, msg);
}

static void sg_save_start(TriadaUi* ui) {
    if(!s_cur_valid) {
        triada_ui_toast(ui, "No signal: record or load .sub");
        return;
    }
    char initial[24];
    snprintf(initial, sizeof(initial), "capture");
    if(triada_board_sd_present()) {
        mkdir(SG_DIR, 0777);
        for(int i = 1; i < 100; i++) {
            char cand[24], path[128];
            snprintf(cand, sizeof(cand), "rec_%02d", i);
            snprintf(path, sizeof(path), "%s/%s.sub", SG_DIR, cand);
            FILE* probe = fopen(path, "rb");
            if(!probe) {
                snprintf(initial, sizeof(initial), "%s", cand);
                break;
            }
            fclose(probe);
        }
    }
    ui_text_input(ui, "Save as (.sub)", initial, false, 24, sg_save_done, NULL);
}

static bool sg_read_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_read_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_read_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_LEFT && ev == TRIADA_KEY_SHORT) {
        if(s_recording) triada_ui_toast(ui, "Stop recording first");
        else if(s_read_list.sel == SG_READ_BAND) {
            s_band = sg_band_cycle(-1);
            s_custom_freq_hz = 0;
            if(s_dev_ready) triada_subghz_set_band(&s_dev, s_band);
            ui->dirty = true;
        } else if(s_read_list.sel == SG_READ_REPEATS) {
            s_repeat_idx = (uint8_t)((s_repeat_idx + SG_REPEAT_CHOICES - 1) % SG_REPEAT_CHOICES);
            ui->dirty = true;
        }
        return true;
    }
    if(key == TRIADA_KEY_RIGHT && ev == TRIADA_KEY_SHORT) {
        if(s_recording) triada_ui_toast(ui, "Stop recording first");
        else if(s_read_list.sel == SG_READ_BAND) {
            s_band = sg_band_cycle(+1);
            s_custom_freq_hz = 0;
            if(s_dev_ready) triada_subghz_set_band(&s_dev, s_band);
            ui->dirty = true;
        } else if(s_read_list.sel == SG_READ_REPEATS) {
            s_repeat_idx = (uint8_t)((s_repeat_idx + 1) % SG_REPEAT_CHOICES);
            ui->dirty = true;
        }
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        switch((int)s_read_list.sel) {
        case SG_READ_BAND:
            if(s_recording) triada_ui_toast(ui, "Stop recording first");
            else sg_freq_edit(ui);
            return true;
        case SG_READ_RECORD:
            if(s_recording) sg_rec_stop(ui);
            else sg_rec_start(ui);
            ui->dirty = true;
            return true;
        case SG_READ_REPEATS:
            if(s_recording) triada_ui_toast(ui, "Stop recording first");
            else {
                s_repeat_idx = (uint8_t)((s_repeat_idx + 1) % SG_REPEAT_CHOICES);
                ui->dirty = true;
            }
            return true;
        case SG_READ_REPLAY:
            if(s_recording) triada_ui_toast(ui, "Stop recording first");
            else sg_replay_current(ui);
            return true;
        case SG_READ_SAVE:
            if(s_recording) triada_ui_toast(ui, "Stop recording first");
            else sg_save_start(ui);
            return true;
        default:
            return true;
        }
    }
    return false;
}

static bool sg_read_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    if(!s_recording) return false;
    if(s_rec_poll_ms != 0 && (now_ms - s_rec_poll_ms) < 12u) return false;
    s_rec_poll_ms = now_ms;

    bool ovf = false;
    size_t room = SG_REC_MAX - s_rec_count;
    if(room == 0) {
        sg_rec_stop(ui);
        ui->dirty = true;
        return true;
    }
    size_t n = triada_subghz_record_poll(&s_dev, s_rec_buf + s_rec_count, room, &ovf);
    s_rec_count += n;
    if(ovf) s_rec_ovf = true;
    if(s_rec_ovf) {
        sg_rec_stop(ui);
        ui->dirty = true;
        return true;
    }
    if((now_ms - s_rec_ui_ms) >= 200u) {
        s_rec_ui_ms = now_ms;
        return true;
    }
    return false;
}

static void sg_read_row(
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
    case SG_READ_BAND:
        snprintf(label, label_cap, "Frequency");
        snprintf(value, value_cap, "%.3f MHz%s", (double)sg_effective_freq() / 1000000.0,
                 s_custom_freq_hz ? "*" : "");
        break;
    case SG_READ_RECORD:
        snprintf(label, label_cap, "Record raw OOK");
        if(s_recording) {
            snprintf(value, value_cap, "STOP %u", (unsigned)s_rec_count);
            *value_color = ui->th->red;
        } else {
            snprintf(value, value_cap, "START");
            *value_color = ui->th->green;
        }
        break;
    case SG_READ_SIGNAL:
        snprintf(label, label_cap, "Signal");
        if(s_cur_valid) {
            if(s_cur.raw && strcmp(s_cur.protocol, "RAW") == 0)
                snprintf(value, value_cap, "RAW %u", (unsigned)s_cur.raw_count);
            else
                snprintf(value, value_cap, "%s", s_cur.protocol);
            *value_color = ui->th->accent_hi;
        } else {
            snprintf(value, value_cap, "none");
            *value_color = ui->th->dim;
        }
        break;
    case SG_READ_REPEATS:
        snprintf(label, label_cap, "Repeats");
        snprintf(value, value_cap, "x%u", (unsigned)sg_repeats());
        break;
    case SG_READ_REPLAY:
        snprintf(label, label_cap, "Replay signal");
        snprintf(value, value_cap, "SEL");
        *value_color = ui->th->accent_hi;
        break;
    case SG_READ_SAVE:
        snprintf(label, label_cap, "Save .sub");
        snprintf(value, value_cap, "SEL");
        *value_color = ui->th->accent_hi;
        break;
    default:
        label[0] = '\0';
        break;
    }
}

static void sg_read_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_read_list, sg_read_row, ui);
}

static const TriadaScreenOps k_sg_read_ops = {
    .name = "subghz-read",
    .enter = sg_read_enter,
    .exit = sg_read_exit,
    .input = sg_read_input,
    .draw = sg_read_draw,
    .tick = sg_read_tick,
};

static TriadaScreen k_sg_read = {
    .ops = &k_sg_read_ops,
    .title = "Read / replay",
    .hints = "SEL change/run   LEFT/RIGHT +/-   hold UP back",
};

static TriadaScreen* sg_read_screen(void) {
    return &k_sg_read;
}

/* ------------------------------------------------------------------------- */
/* Analyzer (captured signal -> protocol / key / TE)                         */
/* ------------------------------------------------------------------------- */

static triada_subghz_analysis_t s_an;
static const triada_subghz_signal_t* s_an_next_src;

/* Analyze either a RAW capture or a parsed key-file signal (the latter is
 * expanded into one on-air frame first). */
static bool sg_analyze_signal(const triada_subghz_signal_t* sig, triada_subghz_analysis_t* out) {
    triada_subghz_analysis_init(out);
    if(!sig) return false;
    if(sig->raw && sig->raw_data && sig->raw_count > 0) {
        return triada_subghz_analyze(sig->raw_data, sig->raw_count, sig->raw_first_level, out);
    }
    uint16_t frame[96];
    size_t n = triada_subghz_signal_build(sig, frame, 96);
    if(n == 0) return false;
    bool ok = triada_subghz_analyze(frame, n, 0, out);
    if(ok) out->repeats = 1;
    return ok;
}

static void sg_analyzer_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    const triada_subghz_signal_t* src = s_an_next_src ? s_an_next_src : (s_cur_valid ? &s_cur : NULL);
    s_an_next_src = NULL;
    sg_analyze_signal(src, &s_an);
    ui->dirty = true;
}

static void sg_analyzer_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int x = 10, y = r.y + 6, w = TRIADA_SCREEN_W - 20, h = r.h - 12;
    gfx_fill_round_rect(c, x, y, w, h, th->radius, th->surface);
    gfx_round_frame(c, x, y, w, h, th->radius, th->border);

    if(!s_cur_valid || !s_cur.raw_data || s_cur.raw_count == 0) {
        const char* l1 = "No captured signal";
        const char* l2 = "Record one in Read / replay first";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(l1, th->font_title)) / 2, y + 30, l1,
                 th->font_title, th->text);
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(l2, th->font_text)) / 2, y + 62, l2,
                 th->font_text, th->dim);
        return;
    }

    gfx_text_clip(c, x + 12, y + 8, w - 24, s_an.valid ? s_an.protocol : "Unknown", th->font_title,
                  s_an.valid ? th->accent_hi : th->yellow);
    gfx_hline(c, x + 12, y + 34, w - 24, th->border);

    char buf[40];
    int ty = y + 41;
    const int kx = x + 14, vx = x + 112;
    if(s_an.valid) {
        snprintf(buf, sizeof(buf), "%u bits", (unsigned)s_an.bit_count);
        gfx_text(c, kx, ty, "Bits", th->font_text, th->dim);
        gfx_text(c, vx, ty, buf, th->font_text, th->text);
        ty += 17;
        int width = (s_an.bit_count + 3) / 4;
        if(width < 1) width = 1;
        snprintf(buf, sizeof(buf), "0x%0*lX", width, (unsigned long)s_an.key);
        gfx_text(c, kx, ty, "Key", th->font_text, th->dim);
        gfx_text(c, vx, ty, buf, th->font_text, th->text);
        ty += 17;
    }
    snprintf(buf, sizeof(buf), "%u us", (unsigned)s_an.te_us);
    gfx_text(c, kx, ty, "TE", th->font_text, th->dim);
    gfx_text(c, vx, ty, buf, th->font_text, th->text);
    ty += 17;
    snprintf(buf, sizeof(buf), "x%u sync %uT%s", (unsigned)s_an.repeats, (unsigned)s_an.sync_ratio,
             s_an.inverted ? " inv" : "");
    gfx_text(c, kx, ty, "Frames", th->font_text, th->dim);
    gfx_text(c, vx, ty, buf, th->font_text, th->text);
}

static const TriadaScreenOps k_sg_analyzer_ops = {
    .name = "subghz-analyzer",
    .enter = sg_analyzer_enter,
    .draw = sg_analyzer_draw,
};

static TriadaScreen k_sg_analyzer = {
    .ops = &k_sg_analyzer_ops,
    .title = "Sub-GHz analyzer",
    .hints = "hold UP back",
};

static TriadaScreen* sg_analyzer_screen(void) {
    return &k_sg_analyzer;
}

/* ------------------------------------------------------------------------- */
/* Brute force (PWM / Princeton-style keys)                                  */
/* ------------------------------------------------------------------------- */

enum {
    SG_BRUTE_BAND = 0,
    SG_BRUTE_BITS,
    SG_BRUTE_TE,
    SG_BRUTE_REPEATS,
    SG_BRUTE_START,
    SG_BRUTE_COUNT,
    SG_BRUTE_RUN,
    SG_BRUTE_PROGRESS,
    SG_BRUTE_ITEMS,
};

static const uint8_t k_brute_bits[] = {10, 12, 14, 16, 20, 24};
static const uint16_t k_brute_te[] = {300, 350, 400, 450, 500};
static const uint8_t k_brute_rep[] = {1, 2, 3};
static const uint32_t k_brute_count[] = {16, 64, 256, 1024, 4096, 16384, 65536};

static TriadaList s_brute_list;
static uint8_t s_brute_bits_idx = 5; /* 24 */
static uint8_t s_brute_te_idx = 2; /* 400 */
static uint8_t s_brute_rep_idx = 0; /* 1 */
static uint32_t s_brute_start_key = 0;
static uint8_t s_brute_count_idx = 2; /* 256 */
static bool s_brute_running;
static uint32_t s_brute_last_ui_ms;

static uint32_t sg_brute_mask(uint8_t bits) {
    return bits >= 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u);
}

static void sg_brute_start(TriadaUi* ui) {
    if(!s_dev_ready) {
        triada_ui_toast(ui, "CC1101 not detected");
        return;
    }
    uint8_t bits = k_brute_bits[s_brute_bits_idx % (sizeof(k_brute_bits) / sizeof(k_brute_bits[0]))];
    uint32_t mask = sg_brute_mask(bits);
    uint32_t start = s_brute_start_key & mask;
    uint32_t count = k_brute_count[s_brute_count_idx % (sizeof(k_brute_count) / sizeof(k_brute_count[0]))];
    if(count > mask + 1u) count = mask + 1u;
    triada_subghz_brute_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.freq_hz = sg_band_freq(s_band);
    cfg.te_us = k_brute_te[s_brute_te_idx % (sizeof(k_brute_te) / sizeof(k_brute_te[0]))];
    cfg.bits = bits;
    cfg.start_key = start;
    cfg.end_key = (start + count - 1u) & mask;
    cfg.repeats = k_brute_rep[s_brute_rep_idx % (sizeof(k_brute_rep) / sizeof(k_brute_rep[0]))];
    if(!triada_subghz_brute_start(&s_dev, &cfg)) {
        triada_ui_toast(ui, "Brute start failed");
        return;
    }
    s_brute_running = true;
    s_brute_last_ui_ms = ui_millis(ui);
}

static void sg_brute_stop(void) {
    if(!s_brute_running) return;
    triada_subghz_brute_stop(&s_dev);
    s_brute_running = false;
}

static void sg_brute_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    sg_ensure();
    s_brute_running = false;
    ui_list_init(&s_brute_list, SG_BRUTE_ITEMS, apps_rows(ui));
}

static void sg_brute_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    sg_brute_stop();
}

static void sg_brute_key_done(TriadaUi* ui, const char* text, void* ctx) {
    (void)ctx;
    uint32_t v = 0;
    bool any = false;
    for(const char* p = text; p && *p; p++) {
        char c = *p;
        int d = -1;
        if(c >= '0' && c <= '9') d = c - '0';
        else if(c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if(c >= 'A' && c <= 'F') d = c - 'A' + 10;
        if(d < 0) continue;
        v = (v << 4) | (uint32_t)d;
        any = true;
    }
    if(any) s_brute_start_key = v;
    ui->dirty = true;
}

static void sg_brute_start_edit(TriadaUi* ui) {
    char initial[12];
    uint8_t bits = k_brute_bits[s_brute_bits_idx % (sizeof(k_brute_bits) / sizeof(k_brute_bits[0]))];
    int width = (bits + 3) / 4;
    if(width < 1) width = 1;
    if(width > 8) width = 8;
    snprintf(initial, sizeof(initial), "%0*lX", width, (unsigned long)(s_brute_start_key & sg_brute_mask(bits)));
    ui_text_input(ui, "Start key (hex)", initial, false, 8, sg_brute_key_done, NULL);
}

static void sg_brute_cycle(int delta) {
    int sel = s_brute_list.sel;
    if(sel == SG_BRUTE_BAND) {
        s_band = sg_band_cycle(delta);
        if(s_dev_ready) triada_subghz_set_band(&s_dev, s_band);
    } else if(sel == SG_BRUTE_BITS) {
        int n = (int)(sizeof(k_brute_bits) / sizeof(k_brute_bits[0]));
        s_brute_bits_idx = (uint8_t)(((int)s_brute_bits_idx + delta + n) % n);
    } else if(sel == SG_BRUTE_TE) {
        int n = (int)(sizeof(k_brute_te) / sizeof(k_brute_te[0]));
        s_brute_te_idx = (uint8_t)(((int)s_brute_te_idx + delta + n) % n);
    } else if(sel == SG_BRUTE_REPEATS) {
        int n = (int)(sizeof(k_brute_rep) / sizeof(k_brute_rep[0]));
        s_brute_rep_idx = (uint8_t)(((int)s_brute_rep_idx + delta + n) % n);
    } else if(sel == SG_BRUTE_COUNT) {
        int n = (int)(sizeof(k_brute_count) / sizeof(k_brute_count[0]));
        s_brute_count_idx = (uint8_t)(((int)s_brute_count_idx + delta + n) % n);
    }
}

static bool sg_brute_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_brute_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_brute_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_LEFT && ev == TRIADA_KEY_SHORT) {
        if(s_brute_running) triada_ui_toast(ui, "Stop brute first");
        else {
            sg_brute_cycle(-1);
            ui->dirty = true;
        }
        return true;
    }
    if(key == TRIADA_KEY_RIGHT && ev == TRIADA_KEY_SHORT) {
        if(s_brute_running) triada_ui_toast(ui, "Stop brute first");
        else {
            sg_brute_cycle(+1);
            ui->dirty = true;
        }
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        int sel = s_brute_list.sel;
        if(sel == SG_BRUTE_RUN) {
            if(s_brute_running) {
                sg_brute_stop();
                triada_ui_toast(ui, "Brute stopped");
            } else {
                sg_brute_start(ui);
            }
            ui->dirty = true;
        } else if(sel == SG_BRUTE_PROGRESS) {
            return true;
        } else if(s_brute_running) {
            triada_ui_toast(ui, "Stop brute first");
        } else if(sel == SG_BRUTE_START) {
            sg_brute_start_edit(ui);
        } else {
            sg_brute_cycle(+1);
            ui->dirty = true;
        }
        return true;
    }
    return false;
}

static bool sg_brute_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    if(!s_brute_running || !s_dev_ready) return false;
    triada_board_spi_lock();
    bool more = triada_subghz_brute_step(&s_dev);
    triada_board_spi_unlock();
    if(!more || !triada_subghz_brute_running(&s_dev)) {
        s_brute_running = false;
        if(ui) triada_ui_toast(ui, "Brute finished");
        return true;
    }
    if((now_ms - s_brute_last_ui_ms) >= 120u) {
        s_brute_last_ui_ms = now_ms;
        return true;
    }
    return false;
}

static void sg_brute_row(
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
    uint8_t bits = k_brute_bits[s_brute_bits_idx % (sizeof(k_brute_bits) / sizeof(k_brute_bits[0]))];
    char keybuf[16];
    switch(index) {
    case SG_BRUTE_BAND:
        snprintf(label, label_cap, "Band");
        snprintf(value, value_cap, "%s", triada_subghz_band_name(s_band));
        break;
    case SG_BRUTE_BITS:
        snprintf(label, label_cap, "Bits");
        snprintf(value, value_cap, "%u", (unsigned)bits);
        break;
    case SG_BRUTE_TE:
        snprintf(label, label_cap, "TE");
        snprintf(value, value_cap, "%u us",
                 (unsigned)k_brute_te[s_brute_te_idx % (sizeof(k_brute_te) / sizeof(k_brute_te[0]))]);
        break;
    case SG_BRUTE_REPEATS:
        snprintf(label, label_cap, "Repeats");
        snprintf(value, value_cap, "x%u",
                 (unsigned)k_brute_rep[s_brute_rep_idx % (sizeof(k_brute_rep) / sizeof(k_brute_rep[0]))]);
        break;
    case SG_BRUTE_START: {
        snprintf(label, label_cap, "Start key");
        int width = (bits + 3) / 4;
        if(width < 1) width = 1;
        snprintf(keybuf, sizeof(keybuf), "0x%0*lX", width, (unsigned long)(s_brute_start_key & sg_brute_mask(bits)));
        snprintf(value, value_cap, "%s", keybuf);
        break;
    }
    case SG_BRUTE_COUNT:
        snprintf(label, label_cap, "Count");
        snprintf(value, value_cap, "%lu",
                 (unsigned long)k_brute_count[s_brute_count_idx % (sizeof(k_brute_count) / sizeof(k_brute_count[0]))]);
        break;
    case SG_BRUTE_RUN:
        snprintf(label, label_cap, "Brute force");
        if(s_brute_running) {
            snprintf(value, value_cap, "STOP");
            *value_color = ui->th->red;
        } else {
            snprintf(value, value_cap, "START");
            *value_color = ui->th->green;
        }
        break;
    case SG_BRUTE_PROGRESS:
        snprintf(label, label_cap, "Progress");
        if(s_brute_running || triada_subghz_brute_total(&s_dev) > 0) {
            int width = (bits + 3) / 4;
            if(width < 1) width = 1;
            snprintf(keybuf, sizeof(keybuf), "0x%0*lX", width, (unsigned long)triada_subghz_brute_current(&s_dev));
            snprintf(value, value_cap, "%s %lu/%lu", keybuf,
                     (unsigned long)triada_subghz_brute_tried(&s_dev),
                     (unsigned long)triada_subghz_brute_total(&s_dev));
        } else {
            snprintf(value, value_cap, "idle");
        }
        break;
    default:
        label[0] = '\0';
        break;
    }
}

static void sg_brute_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_brute_list, sg_brute_row, ui);
}

static const TriadaScreenOps k_sg_brute_ops = {
    .name = "subghz-brute",
    .enter = sg_brute_enter,
    .exit = sg_brute_exit,
    .input = sg_brute_input,
    .draw = sg_brute_draw,
    .tick = sg_brute_tick,
};

static TriadaScreen k_sg_brute = {
    .ops = &k_sg_brute_ops,
    .title = "Brute force",
    .hints = "SEL change/run   LEFT/RIGHT +/-   hold UP back",
};

static TriadaScreen* sg_brute_screen(void) {
    return &k_sg_brute;
}

/* ------------------------------------------------------------------------- */
/* Frequency analyzer (peak finder, calibrated RSSI sweep)                   */
/* ------------------------------------------------------------------------- */

static int8_t s_fa_tmp[SG_SPEC_POINTS];
static float s_fa_lvl[SG_SPEC_POINTS];
static int s_fa_done;
static uint32_t s_fa_peak_hz;
static int s_fa_peak_dbm;

static void sg_freq_reset_state(void) {
    memset(s_fa_tmp, -100, sizeof(s_fa_tmp));
    memset(s_fa_lvl, 0, sizeof(s_fa_lvl));
    s_fa_done = 0;
    s_fa_peak_hz = sg_effective_freq();
    s_fa_peak_dbm = -100;
}

static void sg_freq_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    sg_ensure();
    if(s_dev_ready) triada_subghz_spec_configure(&s_dev, false);
    sg_freq_reset_state();
    ui->dirty = true;
}

static void sg_freq_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    if(s_dev_ready) {
        triada_subghz_set_preset(&s_dev, TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC);
        triada_subghz_set_band(&s_dev, s_band);
    }
}

static void sg_freq_finish_sweep(void) {
    uint32_t lo = 0, hi = 0;
    sg_spec_window(&lo, &hi);
    uint32_t step = (hi - lo) / (SG_SPEC_POINTS - 1);
    if(step < 1000u) step = 1000u;
    int best = 0;
    for(int i = 0; i < SG_SPEC_POINTS; i++) {
        if(s_fa_tmp[i] >= s_fa_tmp[best]) best = i;
    }
    int32_t off_num = 0;
    if(best > 0 && best < SG_SPEC_POINTS - 1) {
        int a = s_fa_tmp[best - 1], m = s_fa_tmp[best], c = s_fa_tmp[best + 1];
        int den = a - 2 * m + c;
        if(den != 0) {
            off_num = (int32_t)(a - c) * 500 / den;
            if(off_num > 500) off_num = 500;
            if(off_num < -500) off_num = -500;
        }
    }
    int64_t hz = (int64_t)lo + (int64_t)best * (int64_t)step + ((int64_t)off_num * (int64_t)step) / 1000;
    s_fa_peak_hz = (uint32_t)hz;
    s_fa_peak_dbm = s_fa_tmp[best];
}

static bool sg_freq_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    (void)ui;
    (void)now_ms;
    if(!s_dev_ready) return false;
    uint32_t lo = 0, hi = 0;
    sg_spec_window(&lo, &hi);
    if(hi <= lo) return false;

    int chunk = 0;
    while(chunk < SG_SPEC_CHUNK && s_fa_done < SG_SPEC_POINTS) {
        int i = s_fa_done;
        uint32_t f = lo + (uint32_t)(((uint64_t)(hi - lo) * (uint64_t)i) / (SG_SPEC_POINTS - 1));
        int8_t dbm = -100;
        if(!triada_subghz_spec_measure(&s_dev, f, &dbm, NULL, 2000)) dbm = -100;
        s_fa_tmp[i] = dbm;
        float lv = ((float)dbm + 100.0f) / 70.0f;
        if(lv < 0.0f) lv = 0.0f;
        if(lv > 1.0f) lv = 1.0f;
        s_fa_lvl[i] = lv;
        s_fa_done++;
        chunk++;
    }
    if(s_fa_done < SG_SPEC_POINTS) return false;
    s_fa_done = 0;
    sg_freq_finish_sweep();
    return true;
}

static bool sg_freq_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(!s_dev_ready) return false;
    if(ev != TRIADA_KEY_SHORT) return false;
    if(key == TRIADA_KEY_LEFT) {
        s_band = sg_band_cycle(-1);
        s_custom_freq_hz = 0;
        sg_freq_reset_state();
        ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_RIGHT) {
        s_band = sg_band_cycle(+1);
        s_custom_freq_hz = 0;
        sg_freq_reset_state();
        ui->dirty = true;
        return true;
    }
    return false;
}

static void sg_freq_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(!s_dev_ready) {
        const char* msg = "CC1101 not detected";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(msg, th->font_text)) / 2, r.y + r.h / 2 - 8,
                 msg, th->font_text, th->red);
        return;
    }

    char ftxt[32];
    snprintf(ftxt, sizeof(ftxt), "%.3f MHz", (double)s_fa_peak_hz / 1000000.0);
    int fw = gfx_text_width(ftxt, th->font_title);
    gfx_text(c, (TRIADA_SCREEN_W - fw) / 2, r.y + 20, ftxt, th->font_title, th->accent_hi);

    char ptxt[40];
    snprintf(ptxt, sizeof(ptxt), "peak %d dBm   band %.3f", s_fa_peak_dbm,
             (double)sg_band_freq(s_band) / 1000000.0);
    int pw = gfx_text_width(ptxt, th->font_text);
    gfx_text(c, (TRIADA_SCREEN_W - pw) / 2, r.y + 50, ptxt, th->font_text, th->text);

    int lvl = (s_fa_peak_dbm + 100) * 100 / 70;
    if(lvl < 0) lvl = 0;
    if(lvl > 100) lvl = 100;
    const int bx = 40, by = r.y + 80, bw = TRIADA_SCREEN_W - 80, bh = 8;
    gfx_round_frame(c, bx, by, bw, bh, 3, th->border);
    int fill = (bw - 4) * lvl / 100;
    if(fill > 0) {
        uint16_t col = lvl > 70 ? th->red : (lvl > 40 ? th->yellow : th->accent);
        gfx_fill_round_rect(c, bx + 2, by + 2, fill, bh - 4, 2, col);
    }
    gfx_text(c, bx, by + 16, "-100", th->font_text, th->dim);
    gfx_text(c, bx + bw - gfx_text_width("-30 dBm", th->font_text), by + 16, "-30 dBm",
             th->font_text, th->dim);

    const char* hint = "Bring a remote close and press a button";
    int hw = gfx_text_width(hint, th->font_text);
    gfx_text(c, (TRIADA_SCREEN_W - hw) / 2, r.y + 118, hint, th->font_text, th->dim);
}

static const TriadaScreenOps k_sg_freq_ops = {
    .name = "subghz-freq",
    .enter = sg_freq_enter,
    .exit = sg_freq_exit,
    .input = sg_freq_input,
    .draw = sg_freq_draw,
    .tick = sg_freq_tick,
};

static TriadaScreen k_sg_freq = {
    .ops = &k_sg_freq_ops,
    .title = "Frequency analyzer",
    .hints = "LEFT/RIGHT band   hold UP back",
};

static TriadaScreen* sg_freq_screen(void) {
    return &k_sg_freq;
}

/* ------------------------------------------------------------------------- */
/* .sub files                                                                */
/* ------------------------------------------------------------------------- */

static char s_files[SG_SUB_MAX_FILES][64];
static int s_file_count;
static TriadaList s_files_list;
static char s_files_note[64];
static char s_detail_title[48];
static triada_subghz_signal_t s_file_sig;
static bool s_file_sig_valid;

static bool sg_ends_sub(const char* s) {
    size_t n = strlen(s);
    if(n < 4) return false;
    const char* e = s + n - 4;
    return e[0] == '.' && (e[1] == 's' || e[1] == 'S') && (e[2] == 'u' || e[2] == 'U') &&
           (e[3] == 'b' || e[3] == 'B');
}

static TriadaScreen* sg_file_detail_screen(void);

static void sg_files_reload(TriadaUi* ui) {
    s_file_count = 0;
    s_files_note[0] = '\0';
    if(!triada_board_sd_present()) {
        snprintf(s_files_note, sizeof(s_files_note), "No SD card");
    } else {
        DIR* d = opendir(SG_DIR);
        if(!d) {
            snprintf(s_files_note, sizeof(s_files_note), "No %s folder", SG_DIR);
        } else {
            struct dirent* e;
            while((e = readdir(d)) != NULL && s_file_count < SG_SUB_MAX_FILES) {
                if(!sg_ends_sub(e->d_name)) continue;
                snprintf(s_files[s_file_count], sizeof(s_files[0]), "%.63s", e->d_name);
                s_file_count++;
            }
            closedir(d);
            if(s_file_count == 0) snprintf(s_files_note, sizeof(s_files_note), "No .sub files in /ext/subghz");
        }
    }
    ui_list_init(&s_files_list, s_file_count, apps_rows(ui));
    if(ui) ui->dirty = true;
}

static void sg_files_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    sg_ensure();
    sg_files_reload(ui);
}

static void sg_files_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    if(s_file_sig_valid) {
        triada_subghz_signal_free(&s_file_sig);
        s_file_sig_valid = false;
    }
}

static bool sg_files_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_files_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_files_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        if(s_file_count == 0) {
            sg_files_reload(ui);
            return true;
        }
        if(!s_dev_ready) {
            triada_ui_toast(ui, "CC1101 not detected");
            return true;
        }
        char path[160];
        snprintf(path, sizeof(path), "%.52s/%.63s", SG_DIR, s_files[s_files_list.sel]);
        FILE* f = fopen(path, "rb");
        if(!f) {
            triada_ui_toast(ui, "Cannot open file");
            return true;
        }
        /* RAW .sub files can be tens of KB; read up to SG_SUB_FILE_MAX. */
        char* text = (char*)malloc(SG_SUB_FILE_MAX + 1);
        if(!text) {
            triada_ui_toast(ui, "Out of memory");
            return true;
        }
        size_t n = fread(text, 1, SG_SUB_FILE_MAX, f);
        fclose(f);
        text[n] = '\0';
        if(s_file_sig_valid) {
            triada_subghz_signal_free(&s_file_sig);
            s_file_sig_valid = false;
        }
        bool parsed = triada_subghz_sub_parse(text, n, &s_file_sig);
        free(text);
        if(!parsed) {
            triada_ui_toast(ui, "Unsupported .sub file");
            return true;
        }
        s_file_sig_valid = true;
        snprintf(s_file_sig.path, sizeof(s_file_sig.path), "%.127s", path);
        snprintf(s_detail_title, sizeof(s_detail_title), "%.28s", s_files[s_files_list.sel]);
        ui_push(ui, sg_file_detail_screen(), +1);
        return true;
    }
    return false;
}

static void sg_files_row(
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
    if(index < 0 || index >= s_file_count) return;
    snprintf(label, label_cap, "%.47s", s_files[index]);
    value[0] = '\0';
}

static void sg_files_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(s_file_count == 0) {
        int nw = gfx_text_width(s_files_note, th->font_text);
        gfx_text(c, (TRIADA_SCREEN_W - nw) / 2, r.y + r.h / 2 - 8, s_files_note, th->font_text,
                 th->dim);
        return;
    }
    TriadaRect lr = r;
    lr.y += 4;
    lr.h -= 4;
    ui_list_draw(c, th, lr, &s_files_list, sg_files_row, ui);
}

static const TriadaScreenOps k_sg_files_ops = {
    .name = "subghz-files",
    .enter = sg_files_enter,
    .exit = sg_files_exit,
    .input = sg_files_input,
    .draw = sg_files_draw,
};

static TriadaScreen k_sg_files = {
    .ops = &k_sg_files_ops,
    .title = ".sub files",
    .hints = "UP/DW move   SEL open   hold UP back",
};

static TriadaScreen* sg_files_screen(void) {
    return &k_sg_files;
}

/* ---- .sub detail ---- */

static bool sg_detail_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        if(!s_file_sig_valid) return true;
        uint8_t rep = sg_repeats();
        if(sg_replay_signal(&s_file_sig, rep)) {
            char msg[40];
            snprintf(msg, sizeof(msg), "Replayed x%u", (unsigned)rep);
            triada_ui_toast(ui, msg);
        } else {
            triada_ui_toast(ui, "Replay failed");
        }
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_LONG) {
        if(!s_file_sig_valid) return true;
        triada_subghz_analysis_t probe;
        if(sg_analyze_signal(&s_file_sig, &probe)) {
            s_an_next_src = &s_file_sig;
            ui_push(ui, sg_analyzer_screen(), +1);
        } else {
            triada_ui_toast(ui, "Analyzer: not recognized");
        }
        return true;
    }
    return false;
}

static void sg_detail_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int x = 10, y = r.y + 6, w = TRIADA_SCREEN_W - 20, h = r.h - 12;
    gfx_fill_round_rect(c, x, y, w, h, th->radius, th->surface);
    gfx_round_frame(c, x, y, w, h, th->radius, th->border);
    if(!s_file_sig_valid) return;
    const triada_subghz_signal_t* s = &s_file_sig;

    gfx_text_clip(c, x + 12, y + 8, w - 24, s_detail_title, th->font_title, th->accent_hi);
    gfx_hline(c, x + 12, y + 34, w - 24, th->border);

    char buf[48];
    int ty = y + 41;
    snprintf(buf, sizeof(buf), "%.3f MHz", (double)(s->frequency ? s->frequency : sg_band_freq(s_band)) / 1000000.0);
    gfx_text(c, x + 14, ty, "Frequency", th->font_text, th->dim);
    gfx_text(c, x + 108, ty, buf, th->font_text, th->text);
    ty += 17;
    gfx_text(c, x + 14, ty, "Protocol", th->font_text, th->dim);
    gfx_text(c, x + 108, ty, s->protocol, th->font_text, th->text);
    ty += 17;
    if(s->raw) {
        snprintf(buf, sizeof(buf), "%u timings", (unsigned)s->raw_count);
        gfx_text(c, x + 14, ty, "RAW data", th->font_text, th->dim);
        gfx_text(c, x + 108, ty, buf, th->font_text, th->text);
    } else {
        snprintf(buf, sizeof(buf), "%u bits  0x%06lX", (unsigned)s->bit, (unsigned long)s->key);
        gfx_text(c, x + 14, ty, "Key", th->font_text, th->dim);
        gfx_text(c, x + 108, ty, buf, th->font_text, th->text);
        ty += 17;
        snprintf(buf, sizeof(buf), "TE %u us", (unsigned)s->te);
        gfx_text(c, x + 14, ty, "Timing", th->font_text, th->dim);
        gfx_text(c, x + 108, ty, buf, th->font_text, th->text);
    }
}

static const TriadaScreenOps k_sg_detail_ops = {
    .name = "subghz-detail",
    .input = sg_detail_input,
    .draw = sg_detail_draw,
};

static TriadaScreen k_sg_detail = {
    .ops = &k_sg_detail_ops,
    .title = "",
    .hints = "SEL replay  hold SEL analyze  hold UP back",
};

static TriadaScreen* sg_file_detail_screen(void) {
    k_sg_detail.title = s_detail_title;
    return &k_sg_detail;
}

/* ------------------------------------------------------------------------- */
/* Chip diagnostic page                                                      */
/* ------------------------------------------------------------------------- */

static char s_diag[160];

static void sg_diag_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    if(sg_ensure()) triada_subghz_diag(&s_dev, s_diag, sizeof(s_diag));
    else snprintf(s_diag, sizeof(s_diag), "CC1101 not detected on SPI2 (CSN GPIO2, GDO0 GPIO21)");
    ui->dirty = true;
}

static void sg_diag_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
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
        int len = 0;
        char tmp[80];
        while(p[len] && p[len] != '\n') {
            int l = len + 1;
            if(l >= (int)sizeof(tmp)) l = (int)sizeof(tmp) - 1;
            memcpy(tmp, p, (size_t)l);
            tmp[l] = '\0';
            if(gfx_text_width(tmp, th->font_text) > maxw) break;
            len++;
        }
        if(len == 0) break;
        if(len >= (int)sizeof(tmp)) len = (int)sizeof(tmp) - 1;
        char line[80];
        memcpy(line, p, (size_t)len);
        line[len] = '\0';
        gfx_text(c, x + 10, ty, line, th->font_text, th->text);
        ty += 16;
        p += len;
        while(*p == ' ' || *p == '\n') p++;
    }
}

static const TriadaScreenOps k_sg_diag_ops = {
    .name = "subghz-diag",
    .enter = sg_diag_enter,
    .draw = sg_diag_draw,
};

static TriadaScreen k_sg_diag = {
    .ops = &k_sg_diag_ops,
    .title = "CC1101 status",
    .hints = "hold UP back",
};

static TriadaScreen* sg_diag_screen(void) {
    return &k_sg_diag;
}

/* ------------------------------------------------------------------------- */
/* Factory                                                                   */
/* ------------------------------------------------------------------------- */

TriadaScreen* app_subghz_screen(void) {
    return &k_sg_menu;
}
