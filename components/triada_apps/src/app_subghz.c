/* Sub-GHz app (CC1101): switchable-band RSSI spectrum, raw OOK record and
 * replay with configurable repeats, Flipper .sub files from /ext/subghz. */

#include "apps_internal.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "esp_log.h"
#include "triada_board.h"
#include "triada_binraw.h"
#include "triada_subghz.h"
#include "triada_rawrec.h"
#include "triada_sg_worker.h"
#include "triada_proto_static.h"
#include "triada_proto_extra.h"
#include "triada_weather.h"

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
    SG_ITEM_READ = 0,
    SG_ITEM_READ_RAW,
    SG_ITEM_WEATHER,
    SG_ITEM_BRUTE,
    SG_ITEM_FILES,
    SG_ITEM_ANALYZER,
    SG_ITEM_FREQ,
    SG_ITEM_SPECTROGRAM,
    SG_ITEM_SPECTRUM,
    SG_ITEM_DIAG,
    SG_ITEM_COUNT
};

static TriadaList s_menu_list;

static TriadaScreen* sg_spectrum_screen(void);
static TriadaScreen* sg_ms_screen(void);
static TriadaScreen* sg_read_screen(void);
static TriadaScreen* sg_readraw_screen(void);
static TriadaScreen* sg_weather_screen(void);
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
        case SG_ITEM_READ:
            ui_push(ui, sg_read_screen(), +1);
            break;
        case SG_ITEM_READ_RAW:
            ui_push(ui, sg_readraw_screen(), +1);
            break;
        case SG_ITEM_WEATHER:
            ui_push(ui, sg_weather_screen(), +1);
            break;
        case SG_ITEM_BRUTE:
            ui_push(ui, sg_brute_screen(), +1);
            break;
        case SG_ITEM_FILES:
            ui_push(ui, sg_files_screen(), +1);
            break;
        case SG_ITEM_ANALYZER:
            ui_push(ui, sg_analyzer_screen(), +1);
            break;
        case SG_ITEM_FREQ:
            ui_push(ui, sg_freq_screen(), +1);
            break;
        case SG_ITEM_SPECTROGRAM:
            ui_push(ui, sg_ms_screen(), +1);
            break;
        case SG_ITEM_SPECTRUM:
            ui_push(ui, sg_spectrum_screen(), +1);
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
    case SG_ITEM_READ:
        snprintf(label, label_cap, "Read");
        value[0] = '\0';
        break;
    case SG_ITEM_READ_RAW:
        snprintf(label, label_cap, "Read RAW");
        value[0] = '\0';
        break;
    case SG_ITEM_WEATHER:
        snprintf(label, label_cap, "Read weather station");
        value[0] = '\0';
        break;
    case SG_ITEM_BRUTE:
        snprintf(label, label_cap, "Bruteforce");
        value[0] = '\0';
        break;
    case SG_ITEM_FILES:
        snprintf(label, label_cap, "Saved");
        value[0] = '\0';
        break;
    case SG_ITEM_ANALYZER:
        snprintf(label, label_cap, "Analyzer");
        value[0] = '\0';
        break;
    case SG_ITEM_FREQ:
        snprintf(label, label_cap, "Frequency analyzer");
        value[0] = '\0';
        break;
    case SG_ITEM_SPECTROGRAM:
        snprintf(label, label_cap, "RF Spectrogram");
        value[0] = '\0';
        break;
    case SG_ITEM_SPECTRUM:
        snprintf(label, label_cap, "RF Spectrum");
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
/* RF Spectrogram вЂ” ported from Momentum's subghz_spectrogram (worker + view) */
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
/* Receiver: full Momentum Read mechanics                                    */
/*   - subghz_worker 30 us spike/same-level edge filter                      */
/*   - streaming static decoders (GateTX, Nice FLO, CAME, Princeton, Linear) */
/*   - extended protocol pack (g1..g6) evaluated over the rolling window     */
/*   - Bin RAW decoder (RSSI-gated, adaptive noise floor) when enabled       */
/*   - 55-entry history: 500 ms hash dedupe, delete-old option, ignore flags */
/* ------------------------------------------------------------------------- */

#define SG_RX_HISTORY_MAX 55
#define SG_RX_WIN_MAX 1024
#define SG_RX_CAPTURE_MAX 1024 /* weather capture buffer */
#define SG_RX_QUIET_MS 250u
#define SG_RX_MIN_PULSES 8u
#define SG_RX_POLL_MS 10u
#define SG_RX_RSSI_MS 100u
#define SG_RX_DUPE_MS 500u
#define SG_RX_EVAL_MIN_MS 30u
#define SG_RX_FREQ_MIN_HZ 290000000u
#define SG_RX_FREQ_MAX_HZ 930000000u
#define SG_RX_HOPPER_COUNT 6
#define SG_RSSI_THR_COUNT 11

/* Protocol type (SubGhzProtocolType in Momentum). */
enum { SG_RXT_UNKNOWN = 0, SG_RXT_STATIC = 1, SG_RXT_DYNAMIC = 2, SG_RXT_RAW = 3, SG_RXT_BINRAW = 6 };

/* Receiver history item. */
typedef struct {
    bool used;
    uint8_t type;
    char protocol[24];
    uint64_t key;
    uint8_t bits;
    uint16_t te_us;
    uint8_t repeats;
    bool inverted;
    bool is_raw;  /* replay/save as RAW timings */
    bool has_key; /* protocol + key decoded (shown even when replayed as RAW) */
    uint32_t freq_hz;
    uint32_t epoch; /* unix time when added (0 = unknown) */
    triada_subghz_signal_t sig;
    uint16_t* raw_buf; /* owned raw capture for is_raw items */
    size_t raw_count;
} sg_rx_item_t;

typedef struct {
    const char* label;
    uint32_t hz;
    triada_subghz_band_t band;
} sg_freq_preset_t;

static const sg_freq_preset_t k_freq_presets[] = {
    {"315.000 MHz", 315000000u, TRIADA_SUBGHZ_BAND_315},
    {"433.050 MHz", 433050000u, TRIADA_SUBGHZ_BAND_433},
    {"433.420 MHz", 433420000u, TRIADA_SUBGHZ_BAND_433},
    {"433.920 MHz", 433920000u, TRIADA_SUBGHZ_BAND_433},
    {"434.420 MHz", 434420000u, TRIADA_SUBGHZ_BAND_433},
    {"868.300 MHz", 868300000u, TRIADA_SUBGHZ_BAND_868},
    {"868.600 MHz", 868600000u, TRIADA_SUBGHZ_BAND_868},
    {"915.000 MHz", 915000000u, TRIADA_SUBGHZ_BAND_915},
};
#define SG_FREQ_PRESET_COUNT ((int)(sizeof(k_freq_presets) / sizeof(k_freq_presets[0])))

/* Momentum's default hopper frequency list. */
static const uint32_t k_hopper_freqs[SG_RX_HOPPER_COUNT] = {315000000u, 390000000u, 430500000u,
                                                            433920000u, 434420000u, 868350000u};

/* RAW threshold choices (Momentum raw_threshold_rssi): index 0 = "-----"
 * (-90 dBm = SUBGHZ_RAW_THRESHOLD_MIN, disables RSSI gating), -85..-40 dBm. */
static const int8_t k_rssi_thr_values[SG_RSSI_THR_COUNT] = {-90, -85, -80, -75, -70, -65,
                                                            -60, -55, -50, -45, -40};

/* Ignore-filter bits (Momentum SubGhzProtocolFilter). */
#define SG_IGN_REVERSRB2 (1u << 0)
#define SG_IGN_ALARMS (1u << 1)
#define SG_IGN_SENSORS (1u << 2)
#define SG_IGN_PRINCETON (1u << 3)
#define SG_IGN_NICEFLORS (1u << 4)

static sg_rx_item_t s_rx_items[SG_RX_HISTORY_MAX];
static int s_rx_item_count;
static int s_rx_sel;
static int s_rx_top;
static bool s_rx_added_any; /* signals added during this receiver session */
static bool s_rx_memory_full;
static uint32_t s_rx_flash_ms;
static uint32_t s_rx_show_time_ms; /* selection shows its time until this ms */

static bool s_rx_recording;
static bool s_rx_enabled;
static uint32_t s_rx_last_poll_ms;
static uint32_t s_rx_last_rssi_ms;
static uint32_t s_rx_anim_ms;
static uint32_t s_rx_freq_hz;
static int8_t s_rx_rssi_dbm = -120;
static int8_t s_rx_peak_dbm = -127;

/* Receiver settings (kept while the app is open; Momentum defaults). */
static uint8_t s_rx_preset = TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC;
static bool s_bin_raw_enabled = false; /* filter |= SubGhzProtocolFlag_BinRAW */
static uint32_t s_rx_ignore_filter;    /* SG_IGN_* bits */
static bool s_delete_old;              /* delete oldest signal when memory is full */
static uint8_t s_rssi_thr_idx = 0;     /* 0 = "-----" (no gating) */
static uint8_t s_hop_mode = 0;         /* 0 = OFF, 1..11 = -90..-40 dBm stay threshold */
static int s_hop_idx = 3;              /* 433.920 MHz */
static uint32_t s_rx_last_hop_ms;
static uint32_t s_rx_hop_stay_until;

/* Streaming receiver pipeline. */
static triada_sg_worker_t s_rx_worker;
static triada_static_rx_t s_rx_static;
static uint16_t s_rx_win[SG_RX_WIN_MAX];
static size_t s_rx_win_count;
static uint8_t s_rx_win_first_level;
static uint16_t s_rx_eval[SG_RX_WIN_MAX + 1];
static bool s_rx_win_new;
static uint32_t s_rx_last_edge_ms;
static uint32_t s_rx_last_eval_ms;
static uint8_t s_rx_next_level;
static bool s_rx_first_run;
static triada_binraw_decoder_t* s_rx_binraw; /* allocated lazily (~8.6 KB) */
static uint16_t s_rx_last_hash;
static uint32_t s_rx_last_hash_ms;
static bool s_rx_has_hash;

static TriadaScreen* sg_config_screen(void);
static TriadaScreen* sg_item_screen(void);
static TriadaScreen* sg_freqpick_screen(void);
static TriadaScreen* sg_readraw_screen(void);
static bool s_cfg_for_raw;

static const char* sg_mod_name(uint8_t preset) {
    return (preset == TRIADA_SUBGHZ_PRESET_OOK_270_ASYNC) ? "AM270" : "AM650";
}

static uint32_t sg_rx_frequency(void) {
    return s_custom_freq_hz ? s_custom_freq_hz : sg_band_freq(s_band);
}

static int8_t sg_thr_dbm(void) {
    return k_rssi_thr_values[s_rssi_thr_idx % SG_RSSI_THR_COUNT];
}

static float sg_hop_stay_threshold(void) {
    return (float)(-90 + 5 * ((int)s_hop_mode - 1));
}

static int sg_hop_index_for_freq(uint32_t hz) {
    for(int i = 0; i < SG_RX_HOPPER_COUNT; i++) {
        if(k_hopper_freqs[i] == hz) return i;
    }
    return 3; /* 433.920 */
}

/* Protocol -> ignore flags (Momentum protocol->flag bits). */
static uint32_t sg_proto_filter_flags(const char* name) {
    if(!name) return 0u;
    if(strcmp(name, "Princeton") == 0) return SG_IGN_PRINCETON;
    if(strcmp(name, "Nice FloR-S") == 0) return SG_IGN_NICEFLORS;
    if(strcmp(name, "Revers_RB2") == 0) return SG_IGN_REVERSRB2;
    if(strcmp(name, "GangQi") == 0 || strcmp(name, "Hollarm") == 0) return SG_IGN_ALARMS;
    if(strcmp(name, "Feron") == 0 || strcmp(name, "Honeywell WDB") == 0 ||
       strcmp(name, "Legrand") == 0 || strcmp(name, "Magellan") == 0)
        return SG_IGN_SENSORS;
    return 0u;
}

static bool sg_rx_ignored(const char* proto) {
    return (sg_proto_filter_flags(proto) & s_rx_ignore_filter) != 0u;
}

static uint16_t sg_proto_hash(const char* name, uint64_t key, uint8_t bits) {
    uint32_t h = 2166136261u;
    for(const char* p = name; p && *p; p++) {
        h ^= (uint8_t)*p;
        h *= 16777619u;
    }
    for(int i = 0; i < 8; i++) {
        h ^= (uint8_t)((key >> (8 * i)) & 0xFFu);
        h *= 16777619u;
    }
    h ^= bits;
    h *= 16777619u;
    return (uint16_t)(h ^ (h >> 16));
}

static uint32_t sg_epoch_now(void) {
    const time_t now = time(NULL);
    return (now > 1577836800) ? (uint32_t)now : 0u;
}

/* "HH:MM:SS" (UTC arithmetic; no timezone database needed). */
static void sg_time_str(uint32_t epoch, char* out, size_t cap) {
    if(epoch == 0) {
        snprintf(out, cap, "--:--:--");
        return;
    }
    const uint32_t s = epoch % 86400u;
    snprintf(out, cap, "%02u:%02u:%02u", (unsigned)(s / 3600u), (unsigned)((s / 60u) % 60u),
             (unsigned)(s % 60u));
}

/* ---- radio session ---- */

static uint32_t sg_rx_listen_freq(void) {
    if(s_hop_mode > 0) return k_hopper_freqs[s_hop_idx % SG_RX_HOPPER_COUNT];
    return sg_rx_frequency();
}

static void sg_rx_receiver_reset(void) {
    /* subghz_receiver_reset(): every decoder back to its reset step. */
    triada_static_rx_reset(&s_rx_static);
    s_rx_win_count = 0;
    s_rx_win_new = false;
    if(s_rx_binraw) triada_binraw_decoder_reset(s_rx_binraw);
}

static bool sg_rx_begin_listen(void) {
    if(!s_dev_ready) return false;
    s_rx_enabled = true;
    const uint32_t f = sg_rx_listen_freq();
    if(s_rx_recording) {
        if(s_rx_freq_hz == f) return true;
        triada_subghz_record_stop(&s_dev);
        s_rx_recording = false;
    }
    triada_subghz_set_preset(&s_dev, (triada_subghz_preset_t)s_rx_preset);
    s_rx_freq_hz = f;
    triada_sg_worker_init(&s_rx_worker);
    triada_static_rx_init(&s_rx_static);
    s_rx_win_count = 0;
    s_rx_win_new = false;
    s_rx_first_run = true;
    s_rx_next_level = 0;
    s_rx_last_edge_ms = 0;
    s_rx_last_eval_ms = 0;
    if(s_bin_raw_enabled && s_rx_binraw) triada_binraw_decoder_init(s_rx_binraw);
    s_rx_last_poll_ms = 0;
    s_rx_last_rssi_ms = 0;
    s_rx_peak_dbm = -127;
    s_rx_hop_stay_until = triada_board_millis() + 250u;
    s_rx_recording = triada_subghz_record_start(&s_dev, f);
    return s_rx_recording;
}

static void sg_rx_end_listen(void) {
    s_rx_enabled = false;
    if(s_rx_recording) {
        triada_subghz_record_stop(&s_dev);
        s_rx_recording = false;
    }
}

/* Called when a child screen (config / signal info) returns to the receiver. */
static void sg_rx_resume(void) {
    if(!s_dev_ready) return;
    s_rx_recording = false;
    s_rx_enabled = false;
    s_rx_last_poll_ms = 0;
    s_rx_last_rssi_ms = 0;
    s_rx_last_hop_ms = 0;
    s_rx_hop_stay_until = 0;
    sg_rx_begin_listen();
}

/* ---- .sub writing (shared with Saved browser) ---- */

static bool sg_ends_sub(const char* s);
static void sg_sanitize_name(char* dst, size_t cap, const char* src);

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

static bool sg_write_sub_file(TriadaUi* ui, const triada_subghz_signal_t* sig, const char* text) {
    if(!sig) return false;
    if(!triada_board_sd_present()) {
        triada_ui_toast(ui, "No SD card");
        return false;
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

    size_t len = triada_subghz_sub_serialize(sig, NULL, 0);
    if(len == 0) {
        triada_ui_toast(ui, "Cannot save this protocol");
        return false;
    }
    char* buf = (char*)malloc(len + 1);
    if(!buf) {
        triada_ui_toast(ui, "Out of memory");
        return false;
    }
    size_t w = triada_subghz_sub_serialize(sig, buf, len + 1);
    FILE* f = (w > 0) ? fopen(path, "wb") : NULL;
    if(!f) {
        free(buf);
        triada_ui_toast(ui, "Cannot write SD");
        return false;
    }
    fwrite(buf, 1, w, f);
    fclose(f);
    free(buf);
    char msg[48];
    snprintf(msg, sizeof(msg), "Saved %.30s", name);
    triada_ui_toast(ui, msg);
    return true;
}

static void sg_save_done(TriadaUi* ui, const char* text, void* ctx) {
    sg_write_sub_file(ui, (const triada_subghz_signal_t*)ctx, text);
}

static void sg_save_prompt(TriadaUi* ui, triada_subghz_signal_t* sig, const char* prefix) {
    if(!sig) return;
    const char* pfx = (prefix && prefix[0]) ? prefix : "rec";
    char initial[24];
    snprintf(initial, sizeof(initial), "%s_01", pfx);
    if(triada_board_sd_present()) {
        mkdir(SG_DIR, 0777);
        for(int i = 1; i < 100; i++) {
            char cand[24], path[128];
            snprintf(cand, sizeof(cand), "%s_%02d", pfx, i);
            snprintf(path, sizeof(path), "%s/%s.sub", SG_DIR, cand);
            FILE* probe = fopen(path, "rb");
            if(!probe) {
                snprintf(initial, sizeof(initial), "%s", cand);
                break;
            }
            fclose(probe);
        }
    }
    ui_text_input(ui, "Save as (.sub)", initial, false, 24, sg_save_done, sig);
}

/* ---- signal formatting / history ---- */

/* Format a decoded key as 0x... with just enough hex digits for bit_count
 * (up to 64 bits). Shared by the receiver list, item card and analyzer. */
static void sg_fmt_key(char* out, size_t cap, uint64_t key, uint8_t bits) {
    int width = ((int)bits + 3) / 4;
    if(width < 1) width = 1;
    if(width > 16) width = 16;
    snprintf(out, cap, "0x%0*llX", width, (unsigned long long)key);
}

static void sg_rx_item_clear(sg_rx_item_t* it) {
    if(!it) return;
    if(it->raw_buf) {
        free(it->raw_buf);
        it->raw_buf = NULL;
    }
    memset(it, 0, sizeof(*it));
}

static void sg_rx_history_clear(void) {
    for(int i = 0; i < s_rx_item_count; i++) sg_rx_item_clear(&s_rx_items[i]);
    s_rx_item_count = 0;
    s_rx_sel = 0;
    s_rx_top = 0;
    s_rx_has_hash = false;
    s_rx_memory_full = false;
}

static void sg_rx_history_remove(int idx) {
    if(idx < 0 || idx >= s_rx_item_count) return;
    sg_rx_item_clear(&s_rx_items[idx]);
    for(int i = idx; i < s_rx_item_count - 1; i++) {
        s_rx_items[i] = s_rx_items[i + 1];
    }
    s_rx_item_count--;
    memset(&s_rx_items[s_rx_item_count], 0, sizeof(s_rx_items[0]));
    if(s_rx_sel >= s_rx_item_count) s_rx_sel = s_rx_item_count > 0 ? s_rx_item_count - 1 : 0;
    if(s_rx_sel < 0) s_rx_sel = 0;
    if(s_rx_sel < s_rx_top) s_rx_top = s_rx_sel;
    s_rx_memory_full = false;
}

/* subghz_history_add_to_history(): hash dedupe inside 500 ms, 55-entry limit,
 * optional auto-delete of the oldest signal. Takes ownership of it->raw_buf. */
static bool sg_rx_history_add(sg_rx_item_t* it, uint32_t now_ms) {
    const uint16_t hash = sg_proto_hash(it->protocol, it->key, it->bits);
    if(s_rx_has_hash && hash == s_rx_last_hash && (now_ms - s_rx_last_hash_ms) < SG_RX_DUPE_MS) {
        s_rx_last_hash_ms = now_ms; /* the duplicate refreshes the window */
        sg_rx_item_clear(it);
        return false;
    }
    s_rx_last_hash = hash;
    s_rx_last_hash_ms = now_ms;
    s_rx_has_hash = true;
    if(s_rx_item_count >= SG_RX_HISTORY_MAX) {
        if(!s_delete_old) {
            s_rx_memory_full = true;
            sg_rx_item_clear(it);
            return false;
        }
        sg_rx_history_remove(0);
    }
    it->used = true;
    it->epoch = sg_epoch_now();
    it->freq_hz = it->freq_hz ? it->freq_hz : (s_rx_freq_hz ? s_rx_freq_hz : sg_rx_frequency());
    it->repeats = it->repeats ? it->repeats : 1u;
    s_rx_items[s_rx_item_count++] = *it;
    memset(it, 0, sizeof(*it)); /* ownership moved */
    s_rx_sel = s_rx_item_count - 1;
    s_rx_added_any = true;
    s_rx_flash_ms = triada_board_millis();
    s_rx_show_time_ms = s_rx_flash_ms + 1500u; /* show time of the new signal */
    s_rx_last_hash_ms = now_ms;
    ESP_LOGI("SubGhzApp", "rx: %s %ub key=0x%llX te=%u x%u @%lu Hz%s", s_rx_items[s_rx_sel].protocol,
             (unsigned)s_rx_items[s_rx_sel].bits, (unsigned long long)s_rx_items[s_rx_sel].key,
             (unsigned)s_rx_items[s_rx_sel].te_us, (unsigned)s_rx_items[s_rx_sel].repeats,
             (unsigned long)s_rx_items[s_rx_sel].freq_hz,
             s_rx_items[s_rx_sel].is_raw ? " (raw)" : "");
    return true;
}

static bool sg_rx_sig_bits_ok(const char* proto, uint8_t bits) {
    if(strcmp(proto, "Princeton") == 0) return bits >= 1u && bits <= 32u;
    if(strcmp(proto, "CAME") == 0) return bits == 12u || bits == 24u;
    if(strcmp(proto, "Nice FLO") == 0) return bits >= 12u && bits <= 24u;
    if(strcmp(proto, "GateTX") == 0) return bits == 24u;
    if(strcmp(proto, "Linear") == 0) return bits == 10u;
    return false;
}

/* Fill frequency/preset defaults shared by all item kinds. */
static void sg_rx_item_base(sg_rx_item_t* it, const char* proto, uint8_t type, uint64_t key,
                            uint8_t bits, uint16_t te_us) {
    memset(it, 0, sizeof(*it));
    snprintf(it->protocol, sizeof(it->protocol), "%s", proto);
    it->type = type;
    it->key = key;
    it->bits = bits;
    it->te_us = te_us;
    it->freq_hz = s_rx_freq_hz ? s_rx_freq_hz : sg_rx_frequency();
    triada_subghz_signal_init(&it->sig);
    it->sig.frequency = it->freq_hz;
    it->sig.preset = s_rx_preset;
}

/* A streaming static decoder (Princeton / CAME / Nice FLO / GateTX / Linear)
 * completed a frame. */
static void sg_rx_handle_static(const triada_static_frame_t* fr, uint32_t now_ms) {
    if(sg_rx_ignored(fr->protocol)) return; /* ignored: no add, no reset */
    sg_rx_item_t it;
    sg_rx_item_base(&it, fr->protocol, SG_RXT_STATIC, fr->key, fr->bit_count, fr->te_us);
    it.has_key = true;
    it.key = fr->key;
    if(sg_rx_sig_bits_ok(fr->protocol, fr->bit_count)) {
        it.is_raw = false;
        snprintf(it.sig.protocol, sizeof(it.sig.protocol), "%s", fr->protocol);
        it.sig.key = (uint32_t)(fr->key & 0xFFFFFFFFu);
        it.sig.bit = fr->bit_count;
        it.sig.te = fr->te_us;
    } else {
        /* decoded but outside the built-in .sub frame builders (e.g. CAME
         * 18/25/42-bit Airforce/Prastel): shown with key, cannot be replayed */
        it.is_raw = true;
    }
    (void)sg_rx_history_add(&it, now_ms);
    sg_rx_receiver_reset();
}

/* Extended protocol pack (g1..g6) decoded a frame from the rolling window. */
static void sg_rx_handle_extra(const triada_proto_extra_t* ex, const uint16_t* buf, size_t n,
                               uint8_t first_level, uint32_t now_ms) {
    if(sg_rx_ignored(ex->protocol)) {
        sg_rx_receiver_reset();
        return;
    }
    sg_rx_item_t it;
    sg_rx_item_base(&it, ex->protocol, SG_RXT_STATIC, ex->key, ex->bit_count, ex->te_us);
    it.has_key = true;
    it.repeats = ex->repeats ? ex->repeats : 1u;
    it.is_raw = true;
    if(n > 0 && buf != NULL) {
        it.raw_buf = (uint16_t*)malloc(n * sizeof(uint16_t));
        if(it.raw_buf) {
            memcpy(it.raw_buf, buf, n * sizeof(uint16_t));
            it.raw_count = n;
            it.sig.raw = true;
            snprintf(it.sig.protocol, sizeof(it.sig.protocol), "RAW");
            it.sig.raw_data = it.raw_buf;
            it.sig.raw_count = n;
            it.sig.raw_first_level = first_level;
        }
    }
    (void)sg_rx_history_add(&it, now_ms);
    sg_rx_receiver_reset();
}

/* Bin RAW decoder completed a capture at an RSSI tick. */
static void sg_rx_handle_binraw(const triada_binraw_decoder_t* d, uint32_t now_ms) {
    const triada_binraw_detail_t* r = &d->result;
    if(!r->valid) return;
    /* key = first chunk, up to 64 bits MSB-first (for display) */
    uint64_t key = 0;
    const uint16_t kb = (r->key_bits > 64u) ? 64u : r->key_bits;
    for(uint16_t i = 0; i < kb; i++) {
        const uint8_t byte = r->key[i >> 3];
        const uint8_t bit = (uint8_t)((byte >> (7u - (i & 7u))) & 1u);
        key = (key << 1) | bit;
    }
    sg_rx_item_t it;
    sg_rx_item_base(&it, "BinRAW", SG_RXT_BINRAW, key, (uint8_t)kb,
                    (r->te_us > 65535u) ? 65535u : (uint16_t)r->te_us);
    it.has_key = true;
    it.is_raw = true;
    size_t n = d->data_raw_ind;
    if(n > SG_RX_WIN_MAX) n = SG_RX_WIN_MAX;
    if(n > 0) {
        it.raw_buf = (uint16_t*)malloc(n * sizeof(uint16_t));
        if(it.raw_buf) {
            uint8_t fl = 0;
            for(size_t i = 0; i < n; i++) {
                int32_t v = d->data_raw[i];
                if(i == 0) fl = (v < 0) ? 0u : 1u;
                if(v < 0) v = -v;
                if(v > 65535) v = 65535;
                it.raw_buf[i] = (uint16_t)v;
            }
            it.raw_count = n;
            it.sig.raw = true;
            snprintf(it.sig.protocol, sizeof(it.sig.protocol), "RAW");
            it.sig.raw_data = it.raw_buf;
            it.sig.raw_count = n;
            it.sig.raw_first_level = fl;
        }
    }
    (void)sg_rx_history_add(&it, now_ms);
    sg_rx_receiver_reset();
}

/* Feed one filtered (worker output) edge through the streaming decoders. */
static void sg_rx_stream_edge(const triada_sg_edge_t* e, uint32_t now_ms) {
    if(s_bin_raw_enabled && s_rx_binraw) {
        triada_binraw_decoder_feed(s_rx_binraw, e->level, e->duration);
    }
    triada_static_event_t ev;
    if(triada_static_rx_feed(&s_rx_static, e->level, e->duration, &ev) != 0u) {
        /* Registry order: GateTX, Nice FLO, CAME, Princeton, Linear. */
        for(int id = 0; id < (int)TRIADA_STATIC_COUNT; id++) {
            if(ev.fired_mask & (1u << id)) {
                if(!sg_rx_ignored(ev.frames[id].protocol)) {
                    sg_rx_handle_static(&ev.frames[id], now_ms);
                    return; /* receiver was reset; this edge is consumed */
                }
            }
        }
        /* all fired protocols are ignored: nothing added, receiver not reset */
    }
    /* append to the rolling window used by the extended protocol pack */
    if(s_rx_win_count >= SG_RX_WIN_MAX) {
        const size_t drop = SG_RX_WIN_MAX / 2u; /* even: parity preserved */
        memmove(s_rx_win, s_rx_win + drop, (s_rx_win_count - drop) * sizeof(uint16_t));
        s_rx_win_count -= drop;
        s_rx_win_first_level ^= (uint8_t)(drop & 1u);
    }
    if(s_rx_win_count == 0u) s_rx_win_first_level = e->level;
    s_rx_win[s_rx_win_count++] =
        (e->duration > 65535u) ? 65535u : (uint16_t)e->duration;
    s_rx_win_new = true;
}

/* Turn drained RMT runs into worker-filtered edges. */
static void sg_rx_process_runs(const uint16_t* runs, size_t n, uint32_t now_ms) {
    if(n == 0) return;
    if(s_rx_first_run) {
        s_rx_next_level = s_dev.rec_first_level & 1u;
        s_rx_first_run = false;
    }
    for(size_t i = 0; i < n; i++) {
        const uint8_t lvl = s_rx_next_level;
        s_rx_next_level ^= 1u;
        triada_sg_edge_t ed;
        if(triada_sg_worker_feed(&s_rx_worker, lvl, runs[i], &ed)) sg_rx_stream_edge(&ed, now_ms);
    }
}

/* Evaluate the extended protocol pack over the rolling window (plus the
 * currently pending LOW run, like a capture that ends on the idle gap). */
static void sg_rx_eval_window(uint32_t now_ms) {
    size_t n = s_rx_win_count;
    if(n < 20u) return;
    memcpy(s_rx_eval, s_rx_win, n * sizeof(uint16_t));
    if(s_dev.rec_run_active && s_dev.rec_run_level == 0u && s_dev.rec_run_us > 0u &&
       n < (size_t)(SG_RX_WIN_MAX + 1)) {
        s_rx_eval[n++] =
            (uint16_t)((s_dev.rec_run_us > 65535u) ? 65535u : s_dev.rec_run_us);
    }
    triada_proto_extra_t ex;
    if(triada_proto_extra_analyze(s_rx_eval, n, s_rx_win_first_level, &ex) && ex.valid) {
        sg_rx_handle_extra(&ex, s_rx_eval, n, s_rx_win_first_level, now_ms);
    }
}

static bool sg_rx_poll_capture(uint32_t now_ms) {
    if(!s_rx_recording) return false;
    bool need = false;
    uint16_t tmp[64];
    for(int guard = 0; guard < 32; guard++) {
        bool ovf = false;
        const size_t n =
            triada_subghz_record_poll(&s_dev, tmp, sizeof(tmp) / sizeof(tmp[0]), &ovf);
        if(n > 0) {
            s_rx_last_edge_ms = now_ms;
            sg_rx_process_runs(tmp, n, now_ms);
            need = true;
        }
        if(ovf) {
            /* stream overrun: subghz_worker overrun callback resets receiver */
            sg_rx_receiver_reset();
        }
        if(n == 0) break;
    }
    /* extended decoders: on new edges, or while the pending idle gap after the
     * last edge keeps growing (gap-terminated frames finalize) */
    if(s_rx_win_count >= 20u) {
        const bool recent = (now_ms - s_rx_last_edge_ms) <= 600u;
        if(s_rx_win_new || (recent && (now_ms - s_rx_last_eval_ms) >= SG_RX_EVAL_MIN_MS)) {
            s_rx_last_eval_ms = now_ms;
            s_rx_win_new = false;
            sg_rx_eval_window(now_ms);
            need = true;
        }
    }
    return need;
}

static int sg_rssi_poll(uint32_t now_ms) {
    if(s_rx_last_rssi_ms != 0 && (now_ms - s_rx_last_rssi_ms) < SG_RX_RSSI_MS) return 0;
    s_rx_last_rssi_ms = now_ms;
    int8_t dbm = -120;
    if(!triada_subghz_read_rssi(&s_dev, &dbm)) return 0;
    int changed = 0;
    if(dbm != s_rx_rssi_dbm) {
        s_rx_rssi_dbm = dbm;
        changed = 1;
    }
    if(dbm > s_rx_peak_dbm) s_rx_peak_dbm = dbm;
    /* Scene tick: subghz_protocol_decoder_bin_raw_data_input_rssi(rssi). */
    if(s_rx_enabled && s_rx_recording && s_bin_raw_enabled && s_rx_binraw) {
        if(triada_binraw_decoder_rssi(s_rx_binraw, (float)dbm)) {
            sg_rx_handle_binraw(s_rx_binraw, now_ms);
            changed = 1;
        }
    }
    return changed;
}

/* ---- replay / save / delete ---- */

static void sg_rx_play_item(TriadaUi* ui, int idx) {
    if(idx < 0 || idx >= s_rx_item_count) return;
    sg_rx_item_t* it = &s_rx_items[idx];
    if(s_rx_recording) {
        triada_subghz_record_stop(&s_dev);
        s_rx_recording = false;
    }
    if(it->sig.frequency == 0) it->sig.frequency = it->freq_hz;
    triada_subghz_set_preset(&s_dev, (triada_subghz_preset_t)(it->sig.preset ? it->sig.preset : s_rx_preset));
    const uint8_t rep = sg_repeats();
    const bool ok = sg_replay_signal(&it->sig, rep);
    if(ok) {
        char msg[40];
        snprintf(msg, sizeof(msg), "Sent x%u", (unsigned)rep);
        triada_ui_toast(ui, msg);
    } else {
        triada_ui_toast(ui, "Send failed");
    }
    if(s_rx_enabled) {
        s_rx_last_poll_ms = 0;
        s_rx_last_rssi_ms = 0;
        s_rx_peak_dbm = -127;
        sg_rx_begin_listen();
    }
}

static void sg_rx_delete_item(TriadaUi* ui, int idx) {
    if(idx < 0 || idx >= s_rx_item_count) return;
    sg_rx_history_remove(idx);
    if(s_rx_item_count == 0) s_rx_added_any = false;
    s_rx_show_time_ms = 0;
    triada_ui_toast(ui, "Deleted");
}

/* Weather decode helper shared with the Read weather station screen. */
static size_t sg_weather_decode_auto(const uint16_t* buf, size_t n, triada_weather_cb_t cb,
                                     void* ctx) {
    size_t got = triada_weather_decode(buf, n, 0, cb, ctx);
    if(got == 0) got = triada_weather_decode(buf, n, 1, cb, ctx);
    return got;
}

/* ---- frequency selection helpers ---- */

static bool sg_freq_set(uint32_t hz) {
    if(hz < SG_RX_FREQ_MIN_HZ || hz > SG_RX_FREQ_MAX_HZ) return false;
    triada_subghz_band_t nb = s_band;
    for(int b = 0; b < (int)TRIADA_SUBGHZ_BAND_COUNT; b++) {
        uint32_t lo = 0, hi = 0;
        triada_subghz_band_range_hz((triada_subghz_band_t)b, &lo, &hi);
        if(hz >= lo && hz <= hi) {
            nb = (triada_subghz_band_t)b;
            break;
        }
    }
    s_band = nb;
    s_custom_freq_hz = (hz == sg_band_freq(nb)) ? 0 : hz;
    return true;
}

static int sg_freq_favorite_index(void) {
    const uint32_t cur = sg_rx_frequency();
    for(int i = 0; i < SG_FREQ_PRESET_COUNT; i++) {
        if(k_freq_presets[i].hz == cur) return i;
    }
    return -1;
}

static void sg_freq_cycle(int delta) {
    int idx = sg_freq_favorite_index();
    if(idx < 0) idx = (delta > 0) ? 0 : SG_FREQ_PRESET_COUNT - 1;
    else idx = (idx + delta + SG_FREQ_PRESET_COUNT) % SG_FREQ_PRESET_COUNT;
    sg_freq_set(k_freq_presets[idx].hz);
}

/* Parse a frequency typed on the keyboard ("433.92", MHz). */
static bool sg_parse_mhz(const char* text, uint32_t* out_hz) {
    double mhz = 0.0;
    double scale = 0.1;
    bool dot = false;
    bool any = false;
    for(const char* p = text; p && *p; p++) {
        const char c = *p;
        if(c == '.' && !dot) {
            dot = true;
            continue;
        }
        if(c < '0' || c > '9') continue;
        any = true;
        if(!dot) mhz = mhz * 10.0 + (double)(c - '0');
        else {
            mhz += (double)(c - '0') * scale;
            scale *= 0.1;
        }
    }
    if(!any || mhz < 290.0 || mhz > 930.0) return false;
    *out_hz = (uint32_t)(mhz * 1000000.0 + 0.5);
    return true;
}

/* ---- strip (frequency / modulation / badge / RSSI), shared by screens ---- */

static void sg_strip_draw_ex(TriadaCanvas* c, const TriadaTheme* th, TriadaRect r, uint32_t freq_hz,
                             uint8_t preset, int8_t rssi_dbm, const char* badge,
                             uint16_t badge_color) {
    const int y = r.y + 2;
    char fbuf[24];
    snprintf(fbuf, sizeof(fbuf), "%.3f MHz", (double)freq_hz / 1000000.0);
    const int fw = gfx_text_width(fbuf, th->font_text);
    gfx_fill_round_rect(c, 8, y, fw + 14, 19, 5, th->surface2);
    gfx_text(c, 15, y + 2, fbuf, th->font_text, th->accent_hi);

    const char* mod = sg_mod_name(preset);
    const int mw = gfx_text_width(mod, th->font_text);
    const int mx = 8 + fw + 14 + 5;
    gfx_fill_round_rect(c, mx, y, mw + 12, 19, 5, th->surface2);
    gfx_text(c, mx + 6, y + 2, mod, th->font_text, th->dim);

    char rtxt[12];
    snprintf(rtxt, sizeof(rtxt), "%d", (int)rssi_dbm);
    const int rw = gfx_text_width(rtxt, th->font_text);
    const int rx = TRIADA_SCREEN_W - 8 - rw;
    gfx_text(c, rx, y + 2, rtxt, th->font_text, th->dim);
    int bx = mx + mw + 12 + 6;
    if(badge && badge[0]) {
        const int bw = gfx_text_width(badge, th->font_text);
        int tx = (bx + rx) / 2 - bw / 2;
        if(tx < bx) tx = bx;
        if(tx + bw > rx - 4) tx = rx - 4 - bw;
        gfx_text(c, tx, y + 2, badge, th->font_text, badge_color);
        bx = tx + bw + 4;
    }
    int barw = rx - 6 - bx;
    if(barw > 96) barw = 96;
    if(barw < 12) barw = 12;
    gfx_fill_round_rect(c, bx, y + 6, barw, 7, 3, th->border);
    int lvl = ((int)rssi_dbm + 100) * barw / 70;
    if(lvl < 0) lvl = 0;
    if(lvl > barw) lvl = barw;
    if(lvl > 2) {
        uint16_t col = (rssi_dbm > -55) ? th->green : (rssi_dbm > -75 ? th->yellow : th->accent);
        gfx_fill_round_rect(c, bx, y + 6, lvl, 7, 3, col);
    }
    gfx_hline(c, 8, y + 24, TRIADA_SCREEN_W - 16, th->border);
}

static void sg_strip_draw(TriadaCanvas* c, const TriadaTheme* th, TriadaRect r, uint32_t freq_hz,
                          uint8_t preset, int8_t rssi_dbm) {
    sg_strip_draw_ex(c, th, r, freq_hz, preset, rssi_dbm, NULL, th->dim);
}

/* ---- receiver screen ---- */

static void sg_read_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    sg_ensure();
    if(!s_dev_ready) return;
    /* subghz_scene_receiver_on_enter(): entering from Start resets history */
    sg_rx_history_clear();
    s_rx_added_any = false;
    s_rx_memory_full = false;
    s_rx_has_hash = false;
    s_rx_rssi_dbm = -120;
    s_rx_peak_dbm = -127;
    s_rx_anim_ms = 0;
    s_rx_show_time_ms = 0;
    if(s_hop_mode > 0) s_hop_idx = sg_hop_index_for_freq(sg_rx_frequency());
    s_rx_recording = false;
    s_rx_enabled = false;
    s_rx_last_poll_ms = 0;
    s_rx_last_rssi_ms = 0;
    s_rx_last_hop_ms = 0;
    s_rx_hop_stay_until = 0;
    sg_rx_begin_listen();
    ui->dirty = true;
}

static void sg_read_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    sg_rx_end_listen();
    if(s_dev_ready) {
        triada_subghz_set_preset(&s_dev, TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC);
        triada_subghz_set_band(&s_dev, s_band);
    }
}

/* "Exit to Sub-GHz Menu? All unsaved data will be lost!" -> exit */
static void sg_read_exit_confirm(TriadaUi* ui, void* ctx) {
    (void)ctx;
    ui_pop(ui); /* Read screen exit: stop RX, restore preset */
}

static bool sg_read_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    (void)ui;
    if(!s_dev_ready || !s_rx_enabled) return false;
    bool need = false;
    if(s_rx_recording && (s_rx_last_poll_ms == 0 || (now_ms - s_rx_last_poll_ms) >= SG_RX_POLL_MS)) {
        s_rx_last_poll_ms = now_ms;
        if(sg_rx_poll_capture(now_ms)) need = true;
    }
    if(sg_rssi_poll(now_ms)) need = true;

    /* Hopping (Momentum receiver config): stay on a frequency while RSSI is
     * above the stay threshold, otherwise move to the next hopper frequency. */
    if(s_hop_mode > 0 && (s_rx_last_hop_ms == 0 || (now_ms - s_rx_last_hop_ms) >= 100u)) {
        s_rx_last_hop_ms = now_ms;
        int8_t rssi = -120;
        if(triada_subghz_read_rssi(&s_dev, &rssi)) {
            if((float)rssi > sg_hop_stay_threshold()) {
                s_rx_hop_stay_until = now_ms + 1000u;
            }
            if((int32_t)(now_ms - s_rx_hop_stay_until) >= 0) {
                s_hop_idx = (s_hop_idx + 1) % SG_RX_HOPPER_COUNT;
                if(s_rx_recording) {
                    triada_subghz_record_stop(&s_dev);
                    s_rx_recording = false;
                }
                s_rx_last_poll_ms = 0;
                s_rx_last_rssi_ms = 0;
                s_rx_peak_dbm = -127;
                s_rx_hop_stay_until = now_ms + 250u;
                sg_rx_begin_listen();
                need = true;
            }
        }
    }

    /* Animate the scanning dots / the new-signal highlight. */
    if(s_rx_item_count == 0 || (now_ms - s_rx_flash_ms) < 650u) {
        if((now_ms / 120u) != (s_rx_anim_ms / 120u)) {
            s_rx_anim_ms = now_ms;
            need = true;
        }
    }
    return need;
}

static void sg_rx_open_config(TriadaUi* ui, bool for_raw) {
    s_cfg_for_raw = for_raw;
    sg_rx_end_listen();
    ui_push(ui, sg_config_screen(), +1);
}

static bool sg_read_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(!s_dev_ready) return false;
    const uint32_t now = triada_board_millis();
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(s_rx_item_count > 0 && s_rx_sel > 0) {
            s_rx_sel--;
            s_rx_show_time_ms = now + 1500u;
            ui->dirty = true;
        }
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(s_rx_item_count > 0 && s_rx_sel < s_rx_item_count - 1) {
            s_rx_sel++;
            s_rx_show_time_ms = now + 1500u;
            ui->dirty = true;
        }
        return true;
    }
    if(key == TRIADA_KEY_LEFT && ev == TRIADA_KEY_SHORT) {
        /* Momentum: Left = Config */
        sg_rx_open_config(ui, false);
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        /* Info card (receiver_info) */
        if(s_rx_item_count > 0) ui_push(ui, sg_item_screen(), +1);
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_LONG) {
        /* Momentum: Right long = delete selected item */
        if(s_rx_item_count > 0) {
            sg_rx_delete_item(ui, s_rx_sel);
            ui->dirty = true;
        }
        return true;
    }
    if(key == TRIADA_KEY_BACK) {
        if(s_rx_added_any) {
            /* subghz_scene_need_saving: Exit to Sub-GHz Menu? */
            ui_confirm(ui, "Exit to Sub-GHz Menu?", "All unsaved data will be lost!", "exit",
                       sg_read_exit_confirm, NULL);
            return true;
        }
        return false; /* pop back to the Sub-GHz menu */
    }
    return false;
}

static void sg_read_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(!s_dev_ready) {
        const char* msg = "CC1101 not detected";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(msg, th->font_text)) / 2, r.y + r.h / 2 - 8,
                 msg, th->font_text, th->red);
        return;
    }
    const uint32_t active_freq = s_rx_freq_hz ? s_rx_freq_hz : sg_rx_listen_freq();
    /* status bar badge: history fill "NN/55" + H (hopping) / B (Bin RAW) */
    char badge[16];
    uint16_t badge_col = th->dim;
    if(s_rx_memory_full) {
        snprintf(badge, sizeof(badge), "FULL");
        badge_col = th->red;
    } else {
        snprintf(badge, sizeof(badge), "%02d/%02d%s%s", s_rx_item_count, SG_RX_HISTORY_MAX,
                 s_hop_mode > 0 ? " H" : "", s_bin_raw_enabled ? " B" : "");
    }
    sg_strip_draw_ex(c, th, r, active_freq, s_rx_preset, s_rx_rssi_dbm, badge, badge_col);

    const int list_y = r.y + 31;
    int rows = (r.y + r.h - list_y) / th->row_h;
    if(rows < 1) rows = 1;

    if(s_rx_item_count == 0) {
        const int cy = r.y + 58;
        const char* head = "Scanning";
        const int hw = gfx_text_width(head, th->font_title);
        gfx_text(c, (TRIADA_SCREEN_W - hw) / 2 - 12, cy, head, th->font_title, th->accent_hi);
        const int phase = (int)((ui_millis(ui) / 300u) % 4u);
        static const char* const dots[4] = {"", ".", "..", "..."};
        gfx_text(c, (TRIADA_SCREEN_W - hw) / 2 + hw - 10, cy, dots[phase], th->font_title,
                 th->accent_hi);
        const char* l2 = s_hop_mode > 0 ? "Hopper scan..." : "Fixed scan...";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(l2, th->font_text)) / 2, cy + 26, l2,
                 th->font_text, th->dim);
        const char* l3 = "Press a remote button near the device";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(l3, th->font_text)) / 2, cy + 42, l3,
                 th->font_text, th->muted);
        if(s_bin_raw_enabled) {
            const char* hb = "Bin RAW ON";
            gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(hb, th->font_text)) / 2, cy + 58, hb,
                     th->font_text, th->green);
        }
        return;
    }

    if(s_rx_sel < s_rx_top) s_rx_top = s_rx_sel;
    if(s_rx_sel >= s_rx_top + rows) s_rx_top = s_rx_sel - rows + 1;
    int max_top = s_rx_item_count - rows;
    if(max_top < 0) max_top = 0;
    if(s_rx_top > max_top) s_rx_top = max_top;
    if(s_rx_top < 0) s_rx_top = 0;

    const uint32_t um = ui_millis(ui);
    const bool flashing = (um - s_rx_flash_ms) < 650u;
    const bool show_time = (int32_t)(s_rx_show_time_ms - um) > 0;
    for(int i = 0; i < rows; i++) {
        const int idx = s_rx_top + i;
        if(idx >= s_rx_item_count) break;
        const int y = list_y + i * th->row_h;
        const bool sel = (idx == s_rx_sel);
        const sg_rx_item_t* it = &s_rx_items[idx];
        if(sel) {
            uint16_t fill = (idx == s_rx_item_count - 1 && flashing) ? th->accent_hi : th->accent;
            gfx_fill_round_rect(c, 8, y, TRIADA_SCREEN_W - 24, th->row_h - 1, th->radius_row, fill);
        }
        uint16_t dotc = (it->type == SG_RXT_BINRAW) ? th->yellow : th->accent_hi;
        if(sel) dotc = th->text;
        gfx_fill_rect(c, 15, y + th->row_h / 2 - 2, 5, 5, dotc);

        char left[36], right[24];
        if(it->has_key) {
            if(it->repeats > 1)
                snprintf(left, sizeof(left), "%s %ub x%u", it->protocol, (unsigned)it->bits,
                         (unsigned)it->repeats);
            else
                snprintf(left, sizeof(left), "%s %ub", it->protocol, (unsigned)it->bits);
            if(sel && show_time) sg_time_str(it->epoch, right, sizeof(right));
            else sg_fmt_key(right, sizeof(right), it->key, it->bits);
        } else {
            snprintf(left, sizeof(left), "%s %u", it->protocol, (unsigned)it->raw_count);
            snprintf(right, sizeof(right), "raw");
        }
        const int rw = gfx_text_width(right, th->font_text);
        gfx_text(c, TRIADA_SCREEN_W - 18 - rw, y + 1, right, th->font_text, sel ? th->text : th->dim);
        gfx_text_clip(c, 26, y + 1, TRIADA_SCREEN_W - 24 - 26 - rw - 8, left, th->font_text,
                      sel ? th->text : th->text);
    }

    if(s_rx_item_count > rows) {
        const int sx = TRIADA_SCREEN_W - 8;
        const int sh = rows * th->row_h;
        gfx_fill_round_rect(c, sx, list_y, 3, sh, 1, th->border);
        int th_h = sh * rows / s_rx_item_count;
        if(th_h < 8) th_h = 8;
        int ty = list_y + (max_top > 0 ? (sh - th_h) * s_rx_top / max_top : 0);
        gfx_fill_round_rect(c, sx, ty, 3, th_h, 1, th->accent);
    }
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
    .title = "Read",
    .hints = "LEFT config  SEL info  hold SEL delete  hold UP back",
};

static TriadaScreen* sg_read_screen(void) {
    return &k_sg_read;
}

/* ---- signal info screen: Send / Save .sub / Delete (receiver_info) ---- */

enum { SG_ACT_SEND = 0, SG_ACT_SAVE, SG_ACT_DELETE, SG_ACT_COUNT };

static int s_item_act;
static char s_item_title[32];

static void sg_item_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    s_item_act = 0;
    if(s_rx_sel >= 0 && s_rx_sel < s_rx_item_count) {
        const sg_rx_item_t* it = &s_rx_items[s_rx_sel];
        if(it->has_key) {
            snprintf(s_item_title, sizeof(s_item_title), "%s %ub", it->protocol,
                     (unsigned)it->bits);
        } else {
            snprintf(s_item_title, sizeof(s_item_title), "%s %u", it->protocol,
                     (unsigned)it->raw_count);
        }
    } else {
        snprintf(s_item_title, sizeof(s_item_title), "Signal");
    }
    ui->dirty = true;
}

static void sg_item_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    sg_rx_resume();
}

static bool sg_item_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(s_rx_sel < 0 || s_rx_sel >= s_rx_item_count) return false;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) &&
       (key == TRIADA_KEY_UP || key == TRIADA_KEY_LEFT)) {
        s_item_act = (s_item_act + SG_ACT_COUNT - 1) % SG_ACT_COUNT;
        ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) &&
       (key == TRIADA_KEY_DOWN || key == TRIADA_KEY_RIGHT)) {
        s_item_act = (s_item_act + 1) % SG_ACT_COUNT;
        ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        if(s_item_act == SG_ACT_SEND) {
            sg_rx_play_item(ui, s_rx_sel);
        } else if(s_item_act == SG_ACT_SAVE) {
            sg_save_prompt(ui, &s_rx_items[s_rx_sel].sig, "rec");
        } else if(s_item_act == SG_ACT_DELETE) {
            const int idx = s_rx_sel;
            sg_rx_delete_item(ui, idx);
            ui_pop(ui); /* back to the receiver, which resumes listening */
        }
        return true;
    }
    return false;
}

static void sg_item_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(s_rx_sel < 0 || s_rx_sel >= s_rx_item_count) return;
    const sg_rx_item_t* it = &s_rx_items[s_rx_sel];
    const int x = 8, y = r.y + 2, w = TRIADA_SCREEN_W - 16;
    const int card_h = it->has_key ? 78 : 64;
    gfx_fill_round_rect(c, x, y, w, card_h, th->radius, th->surface);
    gfx_round_frame(c, x, y, w, card_h, th->radius, th->border);

    char buf[72];
    snprintf(buf, sizeof(buf), "%s", it->protocol);
    gfx_text(c, x + 12, y + 5, buf, th->font_text, th->accent_hi);
    snprintf(buf, sizeof(buf), "x%u", (unsigned)(it->repeats ? it->repeats : 1));
    gfx_text(c, x + w - 12 - gfx_text_width(buf, th->font_text), y + 5, buf, th->font_text, th->dim);

    int ty = y + 23;
    if(!it->has_key) {
        snprintf(buf, sizeof(buf), "RAW  %u pulses", (unsigned)it->raw_count);
        gfx_text(c, x + 12, ty, buf, th->font_title, th->text);
        ty += 24;
    } else {
        sg_fmt_key(buf, sizeof(buf), it->key, it->bits);
        gfx_text(c, x + 12, ty, buf, th->font_title, th->text);
        ty += 26;
    }
    if(!it->has_key) {
        snprintf(buf, sizeof(buf), "%.3f MHz   RAW capture", (double)it->freq_hz / 1000000.0);
        gfx_text_clip(c, x + 12, ty, w - 24, buf, th->font_text, th->dim);
    } else {
        char tbuf[12];
        sg_time_str(it->epoch, tbuf, sizeof(tbuf));
        snprintf(buf, sizeof(buf), "%ub  TE %uus  %.3f MHz  %.8s", (unsigned)it->bits,
                 (unsigned)it->te_us, (double)it->freq_hz / 1000000.0, tbuf);
        gfx_text_clip(c, x + 12, ty, w - 24, buf, th->font_text, th->dim);
    }

    static const char* const labels[SG_ACT_COUNT] = {"Send", "Save .sub", "Delete"};
    const int gap = 6;
    const int bw = (w - 2 * gap) / SG_ACT_COUNT;
    const int bh = 24;
    const int by = y + card_h + 6;
    for(int i = 0; i < SG_ACT_COUNT; i++) {
        const int bx = x + i * (bw + gap);
        const bool sel = (i == s_item_act);
        uint16_t fill = th->surface2;
        if(sel) fill = (i == SG_ACT_DELETE) ? th->red : th->accent;
        gfx_fill_round_rect(c, bx, by, bw, bh, 5, fill);
        if(!sel) gfx_round_frame(c, bx, by, bw, bh, 5, th->border);
        const char* lab = labels[i];
        const int lw = gfx_text_width(lab, th->font_text);
        gfx_text(c, bx + (bw - lw) / 2, by + 4, lab, th->font_text, sel ? th->text : th->dim);
    }
}

static const TriadaScreenOps k_sg_item_ops = {
    .name = "subghz-item",
    .enter = sg_item_enter,
    .exit = sg_item_exit,
    .input = sg_item_input,
    .draw = sg_item_draw,
};

static TriadaScreen k_sg_item = {
    .ops = &k_sg_item_ops,
    .title = "",
    .hints = "SEL run  UP/DW action  hold UP back",
};

static TriadaScreen* sg_item_screen(void) {
    k_sg_item.title = s_item_title;
    return &k_sg_item;
}

/* ---- config screen (receiver and Read RAW share it) ---- */

enum {
    SG_CFG_FREQ = 0,
    SG_CFG_MOD,
    SG_CFG_HOPPING,
    SG_CFG_BINRAW,
    SG_CFG_IGN_REVERS,
    SG_CFG_IGN_ALARMS,
    SG_CFG_IGN_SENSORS,
    SG_CFG_IGN_PRINCETON,
    SG_CFG_IGN_NICEFLORS,
    SG_CFG_DELETE_OLD,
    SG_CFG_RSSITHR,
    SG_CFG_RESET,
    SG_CFG_KIND_COUNT
};

static const uint8_t k_cfg_rx_items[] = {SG_CFG_FREQ,          SG_CFG_MOD,        SG_CFG_HOPPING,
                                         SG_CFG_BINRAW,        SG_CFG_IGN_REVERS, SG_CFG_IGN_ALARMS,
                                         SG_CFG_IGN_SENSORS,   SG_CFG_IGN_PRINCETON,
                                         SG_CFG_IGN_NICEFLORS, SG_CFG_DELETE_OLD, SG_CFG_RESET};
static const uint8_t k_cfg_raw_items[] = {SG_CFG_FREQ, SG_CFG_MOD, SG_CFG_RSSITHR};

static TriadaList s_cfg_list;
static const uint8_t* s_cfg_items = k_cfg_rx_items;
static int s_cfg_count = (int)sizeof(k_cfg_rx_items);

static void sg_rr_threshold_changed(void);

static int sg_cfg_kind_at(int idx) {
    return (idx >= 0 && idx < s_cfg_count) ? (int)s_cfg_items[idx] : -1;
}

static void sg_cfg_ensure_binraw(void) {
    if(!s_rx_binraw) {
        s_rx_binraw = (triada_binraw_decoder_t*)calloc(1, sizeof(*s_rx_binraw));
        if(s_rx_binraw) triada_binraw_decoder_init(s_rx_binraw);
    }
}

static void sg_config_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    sg_ensure();
    if(s_cfg_for_raw) {
        s_cfg_items = k_cfg_raw_items;
        s_cfg_count = (int)sizeof(k_cfg_raw_items);
    } else {
        s_cfg_items = k_cfg_rx_items;
        s_cfg_count = (int)sizeof(k_cfg_rx_items);
    }
    ui_list_init(&s_cfg_list, s_cfg_count, apps_rows(ui));
}

static void sg_config_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    if(s_cfg_for_raw) sg_rr_threshold_changed();
    else sg_rx_resume();
}

static void sg_config_reset_defaults(void) {
    s_band = TRIADA_SUBGHZ_BAND_433;
    s_custom_freq_hz = 0;
    s_rx_preset = TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC;
    s_bin_raw_enabled = false;
    s_rx_ignore_filter = 0;
    s_delete_old = false;
    s_rssi_thr_idx = 0; /* "-----" (= -90 dBm, no RSSI gating) */
    s_hop_mode = 0;
    s_hop_idx = 3;
}

static void sg_config_adjust(int delta) {
    (void)delta;
    switch(sg_cfg_kind_at(s_cfg_list.sel)) {
    case SG_CFG_FREQ:
        sg_freq_cycle(delta);
        break;
    case SG_CFG_MOD:
        s_rx_preset = (s_rx_preset == TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC)
                          ? TRIADA_SUBGHZ_PRESET_OOK_270_ASYNC
                          : TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC;
        break;
    case SG_CFG_HOPPING: {
        int m = ((int)s_hop_mode + delta + 12) % 12;
        if(m != 0 && s_hop_mode == 0) s_hop_idx = sg_hop_index_for_freq(sg_rx_frequency());
        s_hop_mode = (uint8_t)m;
        break;
    }
    case SG_CFG_BINRAW:
        s_bin_raw_enabled = !s_bin_raw_enabled;
        if(s_bin_raw_enabled) {
            sg_cfg_ensure_binraw();
            if(s_rx_binraw) triada_binraw_decoder_init(s_rx_binraw);
        }
        break;
    case SG_CFG_IGN_REVERS:
        s_rx_ignore_filter ^= SG_IGN_REVERSRB2;
        break;
    case SG_CFG_IGN_ALARMS:
        s_rx_ignore_filter ^= SG_IGN_ALARMS;
        break;
    case SG_CFG_IGN_SENSORS:
        s_rx_ignore_filter ^= SG_IGN_SENSORS;
        break;
    case SG_CFG_IGN_PRINCETON:
        s_rx_ignore_filter ^= SG_IGN_PRINCETON;
        break;
    case SG_CFG_IGN_NICEFLORS:
        s_rx_ignore_filter ^= SG_IGN_NICEFLORS;
        break;
    case SG_CFG_DELETE_OLD:
        s_delete_old = !s_delete_old;
        break;
    case SG_CFG_RSSITHR:
        s_rssi_thr_idx = (uint8_t)(((int)s_rssi_thr_idx + delta + SG_RSSI_THR_COUNT) %
                                   SG_RSSI_THR_COUNT);
        sg_rr_threshold_changed();
        break;
    default:
        break;
    }
}

static bool sg_config_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_cfg_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_cfg_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_LEFT && ev == TRIADA_KEY_SHORT) {
        sg_config_adjust(-1);
        ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_RIGHT && ev == TRIADA_KEY_SHORT) {
        sg_config_adjust(+1);
        ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        const int kind = sg_cfg_kind_at(s_cfg_list.sel);
        if(kind == SG_CFG_FREQ) {
            ui_push(ui, sg_freqpick_screen(), +1);
        } else if(kind == SG_CFG_RESET) {
            sg_config_reset_defaults();
            triada_ui_toast(ui, "Defaults restored");
            ui->dirty = true;
        } else {
            sg_config_adjust(+1);
            ui->dirty = true;
        }
        return true;
    }
    return false;
}

static void sg_config_row(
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
    switch(sg_cfg_kind_at(index)) {
    case SG_CFG_FREQ:
        snprintf(label, label_cap, "Frequency");
        snprintf(value, value_cap, "%.3f MHz", (double)sg_rx_frequency() / 1000000.0);
        break;
    case SG_CFG_MOD:
        snprintf(label, label_cap, "Modulation");
        snprintf(value, value_cap, "%s", sg_mod_name(s_rx_preset));
        break;
    case SG_CFG_HOPPING:
        if(s_hop_mode == 0) {
            snprintf(label, label_cap, "Hopping");
            snprintf(value, value_cap, "OFF");
        } else {
            snprintf(label, label_cap, "Hopping RSSI");
            snprintf(value, value_cap, "%.0fdBm", (double)sg_hop_stay_threshold());
        }
        break;
    case SG_CFG_BINRAW:
        snprintf(label, label_cap, "Bin RAW");
        snprintf(value, value_cap, "%s", s_bin_raw_enabled ? "ON" : "OFF");
        break;
    case SG_CFG_IGN_REVERS:
        snprintf(label, label_cap, "Ignore ReversRB2");
        snprintf(value, value_cap, "%s", (s_rx_ignore_filter & SG_IGN_REVERSRB2) ? "ON" : "OFF");
        break;
    case SG_CFG_IGN_ALARMS:
        snprintf(label, label_cap, "Ignore Alarms");
        snprintf(value, value_cap, "%s", (s_rx_ignore_filter & SG_IGN_ALARMS) ? "ON" : "OFF");
        break;
    case SG_CFG_IGN_SENSORS:
        snprintf(label, label_cap, "Ignore Sensors");
        snprintf(value, value_cap, "%s", (s_rx_ignore_filter & SG_IGN_SENSORS) ? "ON" : "OFF");
        break;
    case SG_CFG_IGN_PRINCETON:
        snprintf(label, label_cap, "Ignore Princeton");
        snprintf(value, value_cap, "%s", (s_rx_ignore_filter & SG_IGN_PRINCETON) ? "ON" : "OFF");
        break;
    case SG_CFG_IGN_NICEFLORS:
        snprintf(label, label_cap, "Ignore Nice FloR-S");
        snprintf(value, value_cap, "%s", (s_rx_ignore_filter & SG_IGN_NICEFLORS) ? "ON" : "OFF");
        break;
    case SG_CFG_DELETE_OLD:
        snprintf(label, label_cap, "Delete old signals");
        snprintf(value, value_cap, "%s", s_delete_old ? "ON" : "OFF");
        break;
    case SG_CFG_RSSITHR:
        snprintf(label, label_cap, "RSSI Threshold");
        if(s_rssi_thr_idx == 0) snprintf(value, value_cap, "-----");
        else snprintf(value, value_cap, "%.1f", (double)k_rssi_thr_values[s_rssi_thr_idx]);
        break;
    case SG_CFG_RESET:
        snprintf(label, label_cap, "Reset to default");
        snprintf(value, value_cap, "SEL");
        break;
    default:
        label[0] = '\0';
        break;
    }
}

static void sg_config_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    TriadaRect lr = r;
    lr.y += 4;
    lr.h -= 4;
    ui_list_draw(c, th, lr, &s_cfg_list, sg_config_row, ui);
}

static const TriadaScreenOps k_sg_config_ops = {
    .name = "subghz-config",
    .enter = sg_config_enter,
    .exit = sg_config_exit,
    .input = sg_config_input,
    .draw = sg_config_draw,
};

static TriadaScreen k_sg_config = {
    .ops = &k_sg_config_ops,
    .title = "Config",
    .hints = "SEL/LEFT/RIGHT change  hold UP back",
};

static TriadaScreen* sg_config_screen(void) {
    return &k_sg_config;
}

/* ---- frequency picker (favorites + custom MHz) ---- */

static TriadaList s_pick_list;

static void sg_freqpick_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    ui_list_init(&s_pick_list, SG_FREQ_PRESET_COUNT + 1, apps_rows(ui));
    const int idx = sg_freq_favorite_index();
    if(idx >= 0) {
        s_pick_list.sel = idx;
        ui_list_fix(&s_pick_list);
    }
}

static void sg_freqpick_done(TriadaUi* ui, const char* text, void* ctx) {
    (void)ctx;
    uint32_t hz = 0;
    if(!sg_parse_mhz(text, &hz)) {
        triada_ui_toast(ui, "Enter 290 - 930 MHz");
        return;
    }
    sg_freq_set(hz);
    char msg[40];
    snprintf(msg, sizeof(msg), "Freq %.3f MHz", (double)hz / 1000000.0);
    triada_ui_toast(ui, msg);
    ui_pop(ui); /* picker -> config */
}

static bool sg_freqpick_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_pick_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_pick_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        const int idx = s_pick_list.sel;
        if(idx < SG_FREQ_PRESET_COUNT) {
            sg_freq_set(k_freq_presets[idx].hz);
            ui_pop(ui); /* back to config */
        } else {
            char initial[16];
            snprintf(initial, sizeof(initial), "%.3f", (double)sg_rx_frequency() / 1000000.0);
            ui_text_input(ui, "Frequency (MHz)", initial, false, 10, sg_freqpick_done, NULL);
        }
        return true;
    }
    return false;
}

static void sg_freqpick_row(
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
    if(index < SG_FREQ_PRESET_COUNT) {
        snprintf(label, label_cap, "%s", k_freq_presets[index].label);
        if(k_freq_presets[index].hz == sg_rx_frequency()) {
            snprintf(value, value_cap, "current");
            *value_color = ui->th->green;
        } else {
            value[0] = '\0';
        }
    } else {
        snprintf(label, label_cap, "Custom frequency...");
        if(sg_freq_favorite_index() < 0) {
            snprintf(value, value_cap, "%.3f", (double)sg_rx_frequency() / 1000000.0);
            *value_color = ui->th->green;
        } else {
            snprintf(value, value_cap, "type MHz");
        }
    }
}

static void sg_freqpick_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    TriadaRect lr = r;
    lr.y += 4;
    lr.h -= 4;
    ui_list_draw(c, ui->th, lr, &s_pick_list, sg_freqpick_row, ui);
}

static const TriadaScreenOps k_sg_freqpick_ops = {
    .name = "subghz-freqpick",
    .enter = sg_freqpick_enter,
    .input = sg_freqpick_input,
    .draw = sg_freqpick_draw,
};

static TriadaScreen k_sg_freqpick = {
    .ops = &k_sg_freqpick_ops,
    .title = "Select frequency",
    .hints = "UP/DW move  SEL select  hold UP back",
};

static TriadaScreen* sg_freqpick_screen(void) {
    return &k_sg_freqpick;
}

/* ------------------------------------------------------------------------- */
/* Read RAW: full Momentum Read RAW mechanics                                */
/*   - RAW file recorder (subghz/protocols/raw.c): RAW_.sub written live,    */
/*     RAW_Data blocks of 512 signed samples (+HIGH / -LOW), durations       */
/*     50 us .. 1 s, level-change only, paused while below RSSI threshold    */
/*   - subghz_threshold_rssi: 10-tick low hysteresis, "-----" = no gating    */
/*   - view model: 0..255 bar heights, 100-point trace, "N spl." counter     */
/*   - START -> REC -> IDLE (Erase/Send/Save) -> SAVED (New/Send/More:       */
/*     Decode/Rename/Delete), NeedSaving guard on exit, RAW_ NN.sub names    */
/* ------------------------------------------------------------------------- */

#define SG_RR_RSSI_POINTS TRIADA_RAWREC_RSSI_POINTS
#define SG_RR_REPLAY_MAX 8192
#define SG_RR_TMP_NAME "RAW_"
#define SG_RR_TMP_PATH SG_DIR "/RAW_.sub"
#define SG_RR_GRAPH_MAXBAR 34

enum { SG_RR_START = 0, SG_RR_REC, SG_RR_IDLE, SG_RR_SAVED };
enum { SG_RR_ACT_ERASE = 0, SG_RR_ACT_SEND, SG_RR_ACT_SAVE, SG_RR_ACT_COUNT };
enum { SG_RR_SAV_NEW = 0, SG_RR_SAV_SEND, SG_RR_SAV_MORE, SG_RR_SAV_COUNT };
enum { SG_RR_MORE_DECODE = 0, SG_RR_MORE_RENAME, SG_RR_MORE_DELETE, SG_RR_MORE_COUNT };

static triada_rawrec_t s_rr;
static triada_thr_rssi_t s_rr_thr;
static uint8_t s_rr_state = SG_RR_START;
static uint8_t s_rr_act = SG_RR_ACT_SEND;
static bool s_rr_tx_repeat;
static bool s_rr_recording_dev;
static uint32_t s_rr_last_poll_ms;
static uint32_t s_rr_last_tick_ms;
static uint32_t s_rr_last_tx_ms;
static uint32_t s_rr_anim_ms;
static int8_t s_rr_rssi_dbm = -120;
static uint32_t s_rr_freq_hz;
static uint8_t s_rr_preset;
static char s_rr_hints[64];

static FILE* s_rr_file;
static bool s_rr_file_valid; /* RAW_.sub exists on SD and holds the capture */
static char s_rr_saved_name[32]; /* saved file name (with .sub) in SAVED state */
static uint16_t s_rr_replay[SG_RR_REPLAY_MAX];
static size_t s_rr_replay_count;
static uint8_t s_rr_replay_first_level;
static triada_subghz_signal_t s_rr_sig; /* loaded RAW signal (Send / Decode) */
static bool s_rr_sig_valid;
static triada_sg_worker_t s_rr_worker;
static uint8_t s_rr_next_level;
static bool s_rr_first_run;

static triada_subghz_analysis_t s_an; /* analyzer screen state (defined below) */
static const triada_subghz_signal_t* s_an_next_src;
static bool sg_analyze_signal(const triada_subghz_signal_t* sig, triada_subghz_analysis_t* out);

static TriadaList s_rrmore_list;

static void sg_rr_hints_set(TriadaUi* ui, const char* text) {
    snprintf(s_rr_hints, sizeof(s_rr_hints), "%s", text);
    if(ui) ui->dirty = true;
}

static void sg_rr_threshold_changed(void) {
    triada_thr_rssi_set(&s_rr_thr, (float)sg_thr_dbm());
}

static void sg_rr_replay_clear(void) {
    s_rr_replay_count = 0;
    s_rr_replay_first_level = 0;
    s_rr_sig_valid = false;
    triada_subghz_signal_init(&s_rr_sig);
}

/* raw.c subghz_protocol_raw_save_to_file_write(): one RAW_Data line per
 * 512-sample block; also keeps the first SG_RR_REPLAY_MAX samples in RAM for
 * Send / Decode. */
static void sg_rr_block_cb(void* ctx, const int32_t* samples, size_t count) {
    (void)ctx;
    if(s_rr_file) {
        fputs("RAW_Data:", s_rr_file);
        for(size_t i = 0; i < count; i++) fprintf(s_rr_file, " %ld", (long)samples[i]);
        fputc('\n', s_rr_file);
        fflush(s_rr_file);
    }
    for(size_t i = 0; i < count && s_rr_replay_count < SG_RR_REPLAY_MAX; i++) {
        const int32_t v = samples[i];
        if(s_rr_replay_count == 0) s_rr_replay_first_level = (v < 0) ? 0u : 1u;
        int32_t a = (v < 0) ? -v : v;
        if(a > 65535) a = 65535;
        s_rr_replay[s_rr_replay_count++] = (uint16_t)a;
    }
}

static void sg_rr_sig_sync(void) {
    triada_subghz_signal_init(&s_rr_sig);
    snprintf(s_rr_sig.protocol, sizeof(s_rr_sig.protocol), "RAW");
    s_rr_sig.raw = true;
    s_rr_sig.frequency = s_rr_freq_hz;
    s_rr_sig.preset = s_rr_preset;
    s_rr_sig.raw_data = s_rr_replay;
    s_rr_sig.raw_count = s_rr_replay_count;
    s_rr_sig.raw_first_level = s_rr_replay_first_level;
    s_rr_sig_valid = s_rr_replay_count > 0;
}

static void sg_rr_dev_stop(void) {
    if(s_rr_recording_dev) {
        triada_subghz_record_stop(&s_dev);
        s_rr_recording_dev = false;
    }
}

static void sg_rr_reset_to_start(TriadaUi* ui) {
    sg_rr_dev_stop();
    s_rr_tx_repeat = false;
    if(s_rr_file) {
        fclose(s_rr_file);
        s_rr_file = NULL;
    }
    triada_rawrec_init(&s_rr);
    triada_rawrec_view_reset(&s_rr);
    sg_rr_replay_clear();
    s_rr_file_valid = false;
    s_rr_saved_name[0] = '\0';
    s_rr_state = SG_RR_START;
    s_rr_act = SG_RR_ACT_SEND;
    sg_rr_hints_set(ui, "SEL REC  LEFT config  hold UP back");
}

static void sg_rr_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    sg_ensure();
    triada_rawrec_init(&s_rr);
    triada_thr_rssi_init(&s_rr_thr, (float)sg_thr_dbm());
    s_rr_freq_hz = sg_rx_frequency();
    s_rr_preset = s_rx_preset;
    s_rr_rssi_dbm = -120;
    s_rr_last_tick_ms = 0;
    s_rr_anim_ms = 0;
    s_rr_file = NULL;
    sg_rr_reset_to_start(ui);
}

static void sg_rr_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    s_rr_tx_repeat = false;
    sg_rr_dev_stop();
    if(s_rr_file) {
        fclose(s_rr_file);
        s_rr_file = NULL;
    }
    if(s_dev_ready) {
        triada_subghz_set_preset(&s_dev, TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC);
        triada_subghz_set_band(&s_dev, s_band);
    }
}

static void sg_rr_start_rec(TriadaUi* ui) {
    if(!s_dev_ready) {
        triada_ui_toast(ui, "CC1101 not detected");
        return;
    }
    if(!triada_board_sd_present()) {
        triada_ui_toast(ui, "Requires an SD card");
        return;
    }
    sg_rr_dev_stop();
    s_rr_tx_repeat = false;
    mkdir(SG_DIR, 0777);
    remove(SG_RR_TMP_PATH);
    FILE* f = fopen(SG_RR_TMP_PATH, "wb");
    if(!f) {
        triada_ui_toast(ui, "Cannot open RAW_.sub");
        return;
    }
    s_rr_freq_hz = sg_rx_frequency();
    s_rr_preset = s_rx_preset;
    const char* ps = triada_subghz_preset_name((triada_subghz_preset_t)s_rr_preset);
    fprintf(f,
            "Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: %lu\nPreset: %s\n"
            "Protocol: RAW\n",
            (unsigned long)s_rr_freq_hz, ps);
    fflush(f);
    s_rr_file = f;
    s_rr_file_valid = false;
    s_rr_saved_name[0] = '\0';
    triada_rawrec_init(&s_rr);
    triada_rawrec_open(&s_rr, sg_rr_block_cb, NULL);
    triada_rawrec_view_reset(&s_rr);
    sg_rr_replay_clear();
    triada_thr_rssi_init(&s_rr_thr, (float)sg_thr_dbm());
    triada_sg_worker_init(&s_rr_worker);
    s_rr_first_run = true;
    s_rr_next_level = 0;
    s_rr_rssi_dbm = -120;
    triada_subghz_set_preset(&s_dev, (triada_subghz_preset_t)s_rr_preset);
    if(!triada_subghz_record_start(&s_dev, s_rr_freq_hz)) {
        triada_rawrec_close(&s_rr);
        fclose(s_rr_file);
        s_rr_file = NULL;
        remove(SG_RR_TMP_PATH);
        triada_ui_toast(ui, "Record start failed");
        return;
    }
    s_rr_recording_dev = true;
    s_rr_state = SG_RR_REC;
    s_rr_last_poll_ms = 0;
    s_rr_last_tick_ms = 0;
    s_rr_anim_ms = 0;
    sg_rr_hints_set(ui, "SEL stop  hold UP back");
}

/* Drain the RMT ring through the worker filter into the RAW recorder. */
static void sg_rr_drain_runs(void) {
    uint16_t tmp[64];
    for(int guard = 0; guard < 64; guard++) {
        bool ovf = false;
        const size_t n =
            triada_subghz_record_poll(&s_dev, tmp, sizeof(tmp) / sizeof(tmp[0]), &ovf);
        if(n > 0) {
            if(s_rr_first_run) {
                s_rr_next_level = s_dev.rec_first_level & 1u;
                s_rr_first_run = false;
            }
            for(size_t i = 0; i < n; i++) {
                const uint8_t lvl = s_rr_next_level;
                s_rr_next_level ^= 1u;
                triada_sg_edge_t ed;
                if(triada_sg_worker_feed(&s_rr_worker, lvl, tmp[i], &ed)) {
                    triada_rawrec_feed(&s_rr, ed.level, ed.duration);
                }
            }
        }
        if(n == 0) break;
    }
}

static void sg_rr_stop_rec(TriadaUi* ui) {
    if(s_rr_recording_dev) {
        sg_rr_drain_runs();
        triada_subghz_record_stop(&s_dev);
        s_rr_recording_dev = false;
    }
    /* subghz_protocol_raw_save_to_file_stop(): flush the partial block, close */
    if(triada_rawrec_is_open(&s_rr)) triada_rawrec_close(&s_rr);
    if(s_rr_file) {
        fflush(s_rr_file);
        fclose(s_rr_file);
        s_rr_file = NULL;
    }
    s_rr_file_valid = true;
    sg_rr_sig_sync();
    s_rr_state = SG_RR_IDLE;
    s_rr_act = SG_RR_ACT_SEND;
    sg_rr_hints_set(ui, "SEL run  LEFT/RIGHT  hold SEL repeat");
}

static void sg_rr_erase(TriadaUi* ui) {
    sg_rr_dev_stop();
    remove(SG_RR_TMP_PATH);
    sg_rr_reset_to_start(ui);
}

static void sg_rr_new(TriadaUi* ui) {
    /* LoadKeyIDLE -> Start: forget the saved capture view, keep the file */
    triada_rawrec_init(&s_rr);
    triada_rawrec_view_reset(&s_rr);
    triada_thr_rssi_init(&s_rr_thr, (float)sg_thr_dbm());
    sg_rr_replay_clear();
    s_rr_state = SG_RR_START;
    s_rr_act = SG_RR_ACT_SEND;
    s_rr_tx_repeat = false;
    sg_rr_hints_set(ui, "SEL REC  LEFT config  hold UP back");
}

static bool sg_rr_send_frame(uint8_t repeats) {
    if(!s_dev_ready || !s_rr_sig_valid) return false;
    triada_subghz_set_preset(&s_dev, (triada_subghz_preset_t)s_rr_preset);
    return sg_replay_signal(&s_rr_sig, repeats);
}

static bool sg_rr_name_ok(const char* clean, char* out_path, size_t cap) {
    char name[40];
    if(sg_ends_sub(clean)) snprintf(name, sizeof(name), "%s", clean);
    else snprintf(name, sizeof(name), "%s.sub", clean);
    snprintf(out_path, cap, "%s/%s", SG_DIR, name);
    return true;
}

static void sg_rr_save_done(TriadaUi* ui, const char* text, void* ctx) {
    (void)ctx;
    if(!s_rr_file_valid) return;
    char clean[32], target[128];
    sg_sanitize_name(clean, sizeof(clean), text);
    if(!clean[0]) snprintf(clean, sizeof(clean), "RAW_01");
    sg_rr_name_ok(clean, target, sizeof(target));
    if(strcmp(target, SG_RR_TMP_PATH) == 0) {
        triada_ui_toast(ui, "Pick another name");
        ui_text_input(ui, "Save RAW (.sub)", clean, false, 24, sg_rr_save_done, NULL);
        return;
    }
    {
        FILE* probe = fopen(target, "rb");
        if(probe) {
            fclose(probe);
            triada_ui_toast(ui, "File exists: pick another name");
            ui_text_input(ui, "Save RAW (.sub)", clean, false, 24, sg_rr_save_done, NULL);
            return;
        }
    }
    mkdir(SG_DIR, 0777);
    if(rename(SG_RR_TMP_PATH, target) != 0) {
        triada_ui_toast(ui, "Cannot write SD");
        return;
    }
    /* store the file name (with .sub) for the SAVED state / Rename / Delete */
    const char* slash = strrchr(target, '/');
    snprintf(s_rr_saved_name, sizeof(s_rr_saved_name), "%.31s", slash ? slash + 1 : target);
    s_rr_file_valid = false;
    s_rr_state = SG_RR_SAVED;
    s_rr_act = SG_RR_SAV_SEND;
    sg_rr_hints_set(ui, "SEL run  LEFT/RIGHT  hold UP back");
    char msg[48];
    snprintf(msg, sizeof(msg), "Saved %.30s", s_rr_saved_name);
    triada_ui_toast(ui, msg);
}

static void sg_rr_save_prompt(TriadaUi* ui) {
    if(!s_rr_file_valid) return;
    char initial[24];
    snprintf(initial, sizeof(initial), "RAW_01");
    mkdir(SG_DIR, 0777);
    for(int i = 1; i < 100; i++) {
        char cand[24], path[128];
        snprintf(cand, sizeof(cand), "RAW_%02d", i);
        snprintf(path, sizeof(path), "%s/%s.sub", SG_DIR, cand);
        FILE* probe = fopen(path, "rb");
        if(!probe) {
            snprintf(initial, sizeof(initial), "%s", cand);
            break;
        }
        fclose(probe);
    }
    ui_text_input(ui, "Save RAW (.sub)", initial, false, 24, sg_rr_save_done, NULL);
}

/* ---- Rename / Delete for a saved RAW file (More -> Rename / Delete) ---- */

static void sg_rr_rename_done(TriadaUi* ui, const char* text, void* ctx) {
    (void)ctx;
    if(!s_rr_saved_name[0]) return;
    char clean[32], target[128], oldp[128];
    sg_sanitize_name(clean, sizeof(clean), text);
    if(!clean[0]) return;
    sg_rr_name_ok(clean, target, sizeof(target));
    snprintf(oldp, sizeof(oldp), "%s/%s", SG_DIR, s_rr_saved_name);
    if(strcmp(target, oldp) == 0) return;
    {
        FILE* probe = fopen(target, "rb");
        if(probe) {
            fclose(probe);
            triada_ui_toast(ui, "File exists: pick another name");
            ui_text_input(ui, "Rename RAW (.sub)", clean, false, 24, sg_rr_rename_done, NULL);
            return;
        }
    }
    if(rename(oldp, target) != 0) {
        triada_ui_toast(ui, "Rename failed");
        return;
    }
    const char* slash = strrchr(target, '/');
    snprintf(s_rr_saved_name, sizeof(s_rr_saved_name), "%.31s", slash ? slash + 1 : target);
    triada_ui_toast(ui, "Renamed");
}

static void sg_rr_rename_prompt(TriadaUi* ui) {
    if(!s_rr_saved_name[0]) return;
    char base[32];
    snprintf(base, sizeof(base), "%s", s_rr_saved_name);
    char* dot = strrchr(base, '.');
    if(dot) *dot = '\0';
    ui_text_input(ui, "Rename RAW (.sub)", base, false, 24, sg_rr_rename_done, NULL);
}

static void sg_rr_delete_done(TriadaUi* ui, void* ctx) {
    (void)ctx;
    if(s_rr_saved_name[0]) {
        char path[128];
        snprintf(path, sizeof(path), "%s/%s", SG_DIR, s_rr_saved_name);
        remove(path);
    }
    ui_pop(ui); /* pop the More screen (if open) */
    triada_rawrec_init(&s_rr);
    triada_rawrec_view_reset(&s_rr);
    sg_rr_replay_clear();
    s_rr_saved_name[0] = '\0';
    s_rr_file_valid = false;
    s_rr_state = SG_RR_START;
    s_rr_act = SG_RR_ACT_SEND;
    sg_rr_hints_set(ui, "SEL REC  LEFT config  hold UP back");
    triada_ui_toast(ui, "Deleted");
}

/* ---- More submenu: Decode / Rename / Delete ---- */

static void sg_rrmore_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    ui_list_init(&s_rrmore_list, SG_RR_MORE_COUNT, apps_rows(ui));
}

static bool sg_rrmore_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_rrmore_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_rrmore_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        switch(s_rrmore_list.sel) {
        case SG_RR_MORE_DECODE: {
            triada_subghz_analysis_t probe;
            if(s_rr_sig_valid && sg_analyze_signal(&s_rr_sig, &probe)) {
                s_an_next_src = &s_rr_sig;
                ui_push(ui, sg_analyzer_screen(), +1);
            } else {
                triada_ui_toast(ui, "Decode: not recognized");
            }
            return true;
        }
        case SG_RR_MORE_RENAME:
            sg_rr_rename_prompt(ui);
            return true;
        case SG_RR_MORE_DELETE: {
            char title[48];
            snprintf(title, sizeof(title), "Delete %.28s?", s_rr_saved_name);
            ui_confirm(ui, title, "RAW signal", "delete", sg_rr_delete_done, NULL);
            return true;
        }
        default:
            return true;
        }
    }
    return false;
}

static void sg_rrmore_row(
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
    (void)value;
    (void)value_color;
    static const char* const labels[SG_RR_MORE_COUNT] = {"Decode", "Rename", "Delete"};
    snprintf(label, label_cap, "%s", (index >= 0 && index < SG_RR_MORE_COUNT) ? labels[index] : "");
    if(value_cap) value[0] = '\0';
}

static void sg_rrmore_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_rrmore_list, sg_rrmore_row, ui);
}

static const TriadaScreenOps k_sg_rrmore_ops = {
    .name = "subghz-rrmore",
    .enter = sg_rrmore_enter,
    .input = sg_rrmore_input,
    .draw = sg_rrmore_draw,
};

static TriadaScreen k_sg_rrmore = {
    .ops = &k_sg_rrmore_ops,
    .title = "RAW file",
    .hints = "UP/DW move   SEL open   hold UP back",
};

static TriadaScreen* sg_rrmore_screen(void) {
    return &k_sg_rrmore;
}

/* ---- Read RAW input / tick / draw ---- */

static void sg_rr_exit_confirm(TriadaUi* ui, void* ctx) {
    (void)ctx;
    remove(SG_RR_TMP_PATH);
    s_rr_file_valid = false;
    triada_rawrec_init(&s_rr);
    triada_rawrec_view_reset(&s_rr);
    sg_rr_replay_clear();
    s_rr_state = SG_RR_START;
    ui_pop(ui); /* Read RAW screen exit */
}

static bool sg_readraw_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(!s_dev_ready) return false;
    if(s_rr_state == SG_RR_START) {
        if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
            sg_rr_start_rec(ui);
            return true;
        }
        if((key == TRIADA_KEY_LEFT && ev == TRIADA_KEY_SHORT) ||
           (key == TRIADA_KEY_OK && ev == TRIADA_KEY_LONG)) {
            sg_rx_open_config(ui, true);
            return true;
        }
        return false; /* BACK exits to the Sub-GHz menu */
    }
    if(s_rr_state == SG_RR_REC) {
        if((key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) || key == TRIADA_KEY_BACK) {
            sg_rr_stop_rec(ui);
            return true;
        }
        return true;
    }
    if(s_rr_state == SG_RR_IDLE) {
        if(s_rr_tx_repeat) {
            if(ev == TRIADA_KEY_SHORT || key == TRIADA_KEY_BACK) {
                s_rr_tx_repeat = false;
                sg_rr_hints_set(ui, "SEL run  LEFT/RIGHT  hold SEL repeat");
                return true;
            }
            return true;
        }
        if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) &&
           (key == TRIADA_KEY_UP || key == TRIADA_KEY_LEFT)) {
            s_rr_act = (uint8_t)((s_rr_act + SG_RR_ACT_COUNT - 1) % SG_RR_ACT_COUNT);
            ui->dirty = true;
            return true;
        }
        if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) &&
           (key == TRIADA_KEY_DOWN || key == TRIADA_KEY_RIGHT)) {
            s_rr_act = (uint8_t)((s_rr_act + 1) % SG_RR_ACT_COUNT);
            ui->dirty = true;
            return true;
        }
        if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
            if(s_rr_act == SG_RR_ACT_ERASE) {
                sg_rr_erase(ui);
            } else if(s_rr_act == SG_RR_ACT_SEND) {
                const uint8_t rep = sg_repeats();
                if(sg_rr_send_frame(rep)) {
                    char msg[32];
                    snprintf(msg, sizeof(msg), "Sent x%u", (unsigned)rep);
                    triada_ui_toast(ui, msg);
                } else {
                    triada_ui_toast(ui, "Send failed");
                }
                ui->dirty = true;
            } else if(s_rr_act == SG_RR_ACT_SAVE) {
                sg_rr_save_prompt(ui);
            }
            return true;
        }
        if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_LONG) {
            if(s_rr_act == SG_RR_ACT_SEND && s_rr_sig_valid) {
                s_rr_tx_repeat = true;
                s_rr_last_tx_ms = 0;
                s_rr_anim_ms = 0;
                sg_rr_hints_set(ui, "Sending... any key to stop");
            } else if(s_rr_act == SG_RR_ACT_SAVE) {
                sg_rr_save_prompt(ui);
            }
            return true;
        }
        if(key == TRIADA_KEY_BACK) {
            /* subghz_scene_need_saving: Exit to Sub-GHz Menu? */
            ui_confirm(ui, "Exit to Sub-GHz Menu?", "All unsaved data will be lost!", "exit",
                       sg_rr_exit_confirm, NULL);
            return true;
        }
        return false;
    }
    if(s_rr_state == SG_RR_SAVED) {
        if(s_rr_tx_repeat) {
            if(ev == TRIADA_KEY_SHORT || key == TRIADA_KEY_BACK) {
                s_rr_tx_repeat = false;
                sg_rr_hints_set(ui, "SEL run  LEFT/RIGHT  hold UP back");
                return true;
            }
            return true;
        }
        if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) &&
           (key == TRIADA_KEY_UP || key == TRIADA_KEY_LEFT)) {
            s_rr_act = (uint8_t)((s_rr_act + SG_RR_SAV_COUNT - 1) % SG_RR_SAV_COUNT);
            ui->dirty = true;
            return true;
        }
        if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) &&
           (key == TRIADA_KEY_DOWN || key == TRIADA_KEY_RIGHT)) {
            s_rr_act = (uint8_t)((s_rr_act + 1) % SG_RR_SAV_COUNT);
            ui->dirty = true;
            return true;
        }
        if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
            if(s_rr_act == SG_RR_SAV_NEW) {
                sg_rr_new(ui);
            } else if(s_rr_act == SG_RR_SAV_SEND) {
                const uint8_t rep = sg_repeats();
                if(sg_rr_send_frame(rep)) {
                    char msg[32];
                    snprintf(msg, sizeof(msg), "Sent x%u", (unsigned)rep);
                    triada_ui_toast(ui, msg);
                } else {
                    triada_ui_toast(ui, "Send failed");
                }
            } else if(s_rr_act == SG_RR_SAV_MORE) {
                ui_push(ui, sg_rrmore_screen(), +1);
            }
            return true;
        }
        if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_LONG) {
            if(s_rr_act == SG_RR_SAV_SEND && s_rr_sig_valid) {
                s_rr_tx_repeat = true;
                s_rr_last_tx_ms = 0;
                s_rr_anim_ms = 0;
                sg_rr_hints_set(ui, "Sending... any key to stop");
            }
            return true;
        }
        if(key == TRIADA_KEY_BACK) return false; /* pop back to the menu */
        return false;
    }
    return false;
}

static bool sg_readraw_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    if(!s_dev_ready) return false;
    bool need = false;
    if(s_rr_state == SG_RR_REC) {
        if(s_rr_last_poll_ms == 0 || (now_ms - s_rr_last_poll_ms) >= 10u) {
            s_rr_last_poll_ms = now_ms;
            sg_rr_drain_runs();
            need = true; /* live sample counter */
        }
        if(s_rr_last_tick_ms == 0 || (now_ms - s_rr_last_tick_ms) >= 100u) {
            s_rr_last_tick_ms = now_ms;
            int8_t dbm = -120;
            if(triada_subghz_read_rssi(&s_dev, &dbm)) {
                s_rr_rssi_dbm = dbm;
                /* scene tick: threshold rssi -> view trace + pause recording */
                const bool above = triada_thr_rssi_update(&s_rr_thr, (float)dbm);
                triada_rawrec_pause(&s_rr, !above);
                triada_rawrec_view_rssi(&s_rr, dbm, above);
                need = true;
            }
        }
        if((now_ms / 250u) != (s_rr_anim_ms / 250u)) {
            s_rr_anim_ms = now_ms;
            need = true;
        }
    } else if((s_rr_state == SG_RR_IDLE || s_rr_state == SG_RR_SAVED) && s_rr_tx_repeat) {
        if(s_rr_last_tx_ms == 0 || (now_ms - s_rr_last_tx_ms) >= 60u) {
            s_rr_last_tx_ms = now_ms;
            (void)sg_rr_send_frame(1);
        }
        if((now_ms / 200u) != (s_rr_anim_ms / 200u)) {
            s_rr_anim_ms = now_ms;
            need = true;
        }
    }
    return need;
}

static void sg_raw_strip_draw(TriadaCanvas* c, const TriadaTheme* th, TriadaRect r, uint32_t freq_hz,
                              uint8_t preset, size_t samples) {
    const int y = r.y + 2;
    char fbuf[24];
    snprintf(fbuf, sizeof(fbuf), "%.3f MHz", (double)freq_hz / 1000000.0);
    const int fw = gfx_text_width(fbuf, th->font_text);
    gfx_fill_round_rect(c, 8, y, fw + 14, 19, 5, th->surface2);
    gfx_text(c, 15, y + 2, fbuf, th->font_text, th->accent_hi);

    const char* mod = sg_mod_name(preset);
    const int mw = gfx_text_width(mod, th->font_text);
    const int mx = 8 + fw + 14 + 5;
    gfx_fill_round_rect(c, mx, y, mw + 12, 19, 5, th->surface2);
    gfx_text(c, mx + 6, y + 2, mod, th->font_text, th->dim);

    char sbuf[24];
    snprintf(sbuf, sizeof(sbuf), "%u spl.", (unsigned)samples);
    gfx_text(c, TRIADA_SCREEN_W - 8 - gfx_text_width(sbuf, th->font_text), y + 2, sbuf,
             th->font_text, th->accent_hi);
    gfx_hline(c, 8, y + 24, TRIADA_SCREEN_W - 16, th->border);
}

/* subghz_read_raw_draw_rssi(): 100-slot trace, bar heights 0..255 mapped to
 * the graph height (the reference uses ~34 px for the 0..255 range). */
static void sg_rr_graph_draw(TriadaCanvas* c, const TriadaTheme* th, int x0, int y0, int w, int h) {
    gfx_fill_round_rect(c, x0 - 4, y0 - 2, w + 8, h + 4, 5, th->surface);
    gfx_round_frame(c, x0 - 4, y0 - 2, w + 8, h + 4, 5, th->border);
    gfx_hline(c, x0, y0 + h, w, th->border);

    /* threshold line only when gating is enabled ("-----" hides it) */
    if(s_rssi_thr_idx != 0) {
        int bar = triada_rawrec_rssi_bar(k_rssi_thr_values[s_rssi_thr_idx]);
        if(bar > SG_RR_GRAPH_MAXBAR) bar = SG_RR_GRAPH_MAXBAR;
        const int ty = y0 + h - (bar * h) / SG_RR_GRAPH_MAXBAR;
        for(int x = 0; x < w; x += 8) {
            int seg = w - x;
            if(seg > 4) seg = 4;
            gfx_hline(c, x0 + x, ty, seg, th->yellow);
        }
    }

    const int nslots = s_rr.rssi_wrapped ? (int)SG_RR_RSSI_POINTS : ((int)s_rr.rssi_head + 1);
    for(int i = 0; i < nslots && i < (int)SG_RR_RSSI_POINTS; i++) {
        int slot;
        if(s_rr.rssi_wrapped)
            slot = ((int)s_rr.rssi_head + 1 + i) % (int)SG_RR_RSSI_POINTS;
        else
            slot = i;
        int v = s_rr.rssi_hist[slot];
        if(v <= 0) continue;
        if(v > SG_RR_GRAPH_MAXBAR) v = SG_RR_GRAPH_MAXBAR;
        int bh = (v * h) / SG_RR_GRAPH_MAXBAR;
        if(bh < 1) bh = 1;
        const int x = x0 + (i * w) / SG_RR_RSSI_POINTS;
        const uint16_t col = (v >= 25) ? th->green : ((v >= 12) ? th->accent : th->accent_lo);
        gfx_fill_rect(c, x, y0 + h - bh, 2, bh, col);
    }
    /* live sample / cursor at the head slot */
    {
        int v = s_rr.rssi_cur;
        if(v > SG_RR_GRAPH_MAXBAR) v = SG_RR_GRAPH_MAXBAR;
        int bh = (v * h) / SG_RR_GRAPH_MAXBAR;
        if(bh < 1) bh = 1;
        const int idx = s_rr.rssi_wrapped ? (int)(SG_RR_RSSI_POINTS - 1u) : (int)s_rr.rssi_head;
        const int x = x0 + (idx * w) / SG_RR_RSSI_POINTS;
        gfx_fill_rect(c, x, y0 + h - bh, 2, bh, th->accent_hi);
        gfx_vline(c, x + 1, y0, h, th->accent_hi);
    }
    gfx_text(c, x0 + 3, y0 + 1, "RSSI", th->font_text, th->muted);
    char dbuf[16];
    snprintf(dbuf, sizeof(dbuf), "%d dBm", (int)s_rr.rssi_dbm);
    gfx_text(c, x0 + w - gfx_text_width(dbuf, th->font_text), y0 + 1, dbuf, th->font_text,
             th->dim);
}

static void sg_rr_buttons_draw(TriadaCanvas* c, const TriadaTheme* th, TriadaRect r,
                               const char* const* labels, int count, int sel, bool red_sel) {
    const int x = 8, w = TRIADA_SCREEN_W - 16, gap = 6;
    const int bw = (w - (count - 1) * gap) / count;
    const int bh = 24;
    const int by = r.y + r.h - bh - 4;
    for(int i = 0; i < count; i++) {
        const int bx = x + i * (bw + gap);
        const bool s = (i == sel);
        uint16_t fill = th->surface2;
        if(s) fill = (red_sel && i == 0) ? th->red : th->accent;
        gfx_fill_round_rect(c, bx, by, bw, bh, 5, fill);
        if(!s) gfx_round_frame(c, bx, by, bw, bh, 5, th->border);
        const char* lab = labels[i];
        const int lw = gfx_text_width(lab, th->font_text);
        gfx_text(c, bx + (bw - lw) / 2, by + 4, lab, th->font_text, s ? th->text : th->dim);
    }
}

static void sg_readraw_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(!s_dev_ready) {
        const char* msg = "CC1101 not detected";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(msg, th->font_text)) / 2, r.y + r.h / 2 - 8,
                 msg, th->font_text, th->red);
        return;
    }
    const uint32_t rr_freq = (s_rr_state == SG_RR_START) ? sg_rx_frequency() : s_rr_freq_hz;
    const uint8_t rr_preset = (s_rr_state == SG_RR_START) ? s_rx_preset : s_rr_preset;
    const size_t samples =
        (s_rr_state == SG_RR_REC || s_rr_state == SG_RR_IDLE) ? triada_rawrec_sample_count(&s_rr)
                                                               : s_rr_replay_count;
    sg_raw_strip_draw(c, th, r, rr_freq, rr_preset, samples);
    sg_rr_graph_draw(c, th, 12, r.y + 33, TRIADA_SCREEN_W - 24, 46);

    const int sy = r.y + 84;
    if(s_rr_state == SG_RR_START) {
        const char* l1 = "Press SEL to record RAW";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(l1, th->font_text)) / 2, sy, l1, th->font_text,
                 th->text);
        static const char* const labels[2] = {"Config", "REC"};
        sg_rr_buttons_draw(c, th, r, labels, 2, 1, false);
    } else if(s_rr_state == SG_RR_REC) {
        const bool blink = ((ui_millis(ui) / 250u) & 1u) != 0;
        const char* rec = blink ? "REC" : "rec";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(rec, th->font_title)) / 2, sy - 4, rec,
                 th->font_title, th->red);
        const char* l2 = "SEL stops recording";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(l2, th->font_text)) / 2, sy + 15, l2,
                 th->font_text, th->dim);
    } else if(s_rr_state == SG_RR_IDLE) {
        const char* l1;
        uint16_t lcol = th->dim;
        if(s_rr_tx_repeat) {
            l1 = "Sending... any key stops";
            lcol = th->yellow;
        } else if(samples == 0) {
            l1 = "No samples - Erase to restart";
            lcol = th->yellow;
        } else {
            l1 = "Stopped: choose an action";
        }
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(l1, th->font_text)) / 2, sy, l1, th->font_text,
                 lcol);
        static const char* const labels[SG_RR_ACT_COUNT] = {"Erase", "Send", "Save"};
        sg_rr_buttons_draw(c, th, r, labels, SG_RR_ACT_COUNT, s_rr_act, true);
    } else if(s_rr_state == SG_RR_SAVED) {
        const char* l1 = s_rr_saved_name[0] ? s_rr_saved_name : "Saved";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(l1, th->font_text)) / 2, sy, l1, th->font_text,
                 th->green);
        if(s_rr_tx_repeat) {
            const char* l2 = "Sending... any key stops";
            gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(l2, th->font_text)) / 2, sy + 15, l2,
                     th->font_text, th->yellow);
        }
        static const char* const labels[SG_RR_SAV_COUNT] = {"New", "Send", "More"};
        sg_rr_buttons_draw(c, th, r, labels, SG_RR_SAV_COUNT, s_rr_act, false);
    }
}

static const TriadaScreenOps k_sg_readraw_ops = {
    .name = "subghz-readraw",
    .enter = sg_rr_enter,
    .exit = sg_rr_exit,
    .input = sg_readraw_input,
    .draw = sg_readraw_draw,
    .tick = sg_readraw_tick,
};

static TriadaScreen k_sg_readraw = {
    .ops = &k_sg_readraw_ops,
    .title = "Read RAW",
    .hints = s_rr_hints,
};

static TriadaScreen* sg_readraw_screen(void) {
    return &k_sg_readraw;
}

/* ------------------------------------------------------------------------- */
/* Weather station receiver (Oregon / LaCrosse / Acurite / Bresser / ...)    */
/* ------------------------------------------------------------------------- */

#define SG_WS_MAX 8
#define SG_WS_FREQ_COUNT 4

static const uint32_t k_ws_freqs[SG_WS_FREQ_COUNT] = {433920000u, 434420000u, 315000000u, 868300000u};

typedef struct {
    bool used;
    triada_weather_reading_t r;
    uint32_t freq_hz;
    uint32_t last_ms;
    uint32_t epoch;
    uint8_t count;
} sg_ws_item_t;

static sg_ws_item_t s_ws_items[SG_WS_MAX];
static int s_ws_count;
static int s_ws_sel;
static int s_ws_top;
static int s_ws_freq_idx;
static uint16_t s_ws_buf[SG_RX_CAPTURE_MAX];
static size_t s_ws_buf_count;
static bool s_ws_recording;
static uint32_t s_ws_last_data_ms;
static uint32_t s_ws_last_poll_ms;
static uint32_t s_ws_rssi_ms;
static uint32_t s_ws_last_ms;
static uint32_t s_ws_anim_ms;
static uint32_t s_ws_freq_hz;
static int8_t s_ws_rssi = -120;

static uint32_t sg_ws_freq_hz(void) {
    return k_ws_freqs[s_ws_freq_idx % SG_WS_FREQ_COUNT];
}

static void sg_ws_end(void) {
    if(s_ws_recording) {
        triada_subghz_record_stop(&s_dev);
        s_ws_recording = false;
    }
    s_ws_buf_count = 0;
}

static bool sg_ws_begin(void) {
    if(!s_dev_ready) return false;
    sg_ws_end();
    const uint32_t f = sg_ws_freq_hz();
    triada_subghz_set_preset(&s_dev, TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC);
    s_ws_freq_hz = f;
    s_ws_buf_count = 0;
    s_ws_last_data_ms = triada_board_millis();
    s_ws_last_poll_ms = 0;
    s_ws_rssi_ms = 0;
    s_ws_recording = triada_subghz_record_start(&s_dev, f);
    return s_ws_recording;
}

typedef struct {
    bool any;
    int score;
    triada_weather_reading_t best;
} sg_ws_collect_t;

static void sg_ws_cb(const triada_weather_reading_t* r, void* ctx) {
    sg_ws_collect_t* c = (sg_ws_collect_t*)ctx;
    if(!r || !c) return;
    int score = 0;
    if(r->has_id) score += 1;
    if(r->has_temp) score += 4;
    if(r->has_humidity) score += 3;
    if(r->has_channel) score += 1;
    if(!c->any || score > c->score) {
        c->best = *r;
        c->score = score;
        c->any = true;
    }
}

static void sg_ws_add(const triada_weather_reading_t* r, uint32_t now_ms) {
    if(!r || (!r->has_temp && !r->has_humidity)) return;
    const time_t now_s = time(NULL);
    const uint32_t epoch = (now_s > 1577836800) ? (uint32_t)now_s : 0;
    /* Same sensor (protocol + id) already on screen: refresh and move to top. */
    for(int i = 0; i < s_ws_count; i++) {
        sg_ws_item_t* it = &s_ws_items[i];
        const bool same_proto = strncmp(it->r.protocol, r->protocol, sizeof(it->r.protocol)) == 0;
        const bool same_id = (it->r.has_id == r->has_id) && (!r->has_id || it->r.id == r->id);
        if(same_proto && same_id) {
            sg_ws_item_t tmp = *it;
            tmp.r = *r;
            tmp.freq_hz = s_ws_freq_hz;
            tmp.last_ms = now_ms;
            tmp.epoch = epoch;
            if(tmp.count < 255u) tmp.count++;
            for(int k = i; k > 0; k--) s_ws_items[k] = s_ws_items[k - 1];
            s_ws_items[0] = tmp;
            s_ws_sel = 0;
            s_ws_top = 0;
            s_ws_last_ms = now_ms;
            return;
        }
    }
    if(s_ws_count >= SG_WS_MAX) s_ws_count = SG_WS_MAX - 1;
    else s_ws_count++;
    for(int k = s_ws_count - 1; k > 0; k--) s_ws_items[k] = s_ws_items[k - 1];
    sg_ws_item_t* it = &s_ws_items[0];
    memset(it, 0, sizeof(*it));
    it->used = true;
    it->r = *r;
    it->freq_hz = s_ws_freq_hz;
    it->last_ms = now_ms;
    it->epoch = epoch;
    it->count = 1;
    s_ws_sel = 0;
    s_ws_top = 0;
    s_ws_last_ms = now_ms;
    ESP_LOGI("SubGhzApp", "weather: %s id=0x%04lX temp=%.1fC hum=%u%% @%lu Hz",
             it->r.protocol, (unsigned long)(it->r.has_id ? it->r.id : 0u),
             it->r.has_temp ? (double)it->r.temp_c : 0.0, (unsigned)(it->r.has_humidity ? it->r.humidity_pct : 0u),
             (unsigned long)it->freq_hz);
}

static void sg_ws_clear_list(void) {
    memset(s_ws_items, 0, sizeof(s_ws_items));
    s_ws_count = 0;
    s_ws_sel = 0;
    s_ws_top = 0;
}

static void sg_ws_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    sg_ensure();
    if(!s_dev_ready) return;
    s_ws_recording = false;
    s_ws_rssi = -120;
    s_ws_anim_ms = 0;
    s_ws_last_ms = 0;
    sg_ws_clear_list();
    sg_ws_begin();
    ui->dirty = true;
}

static void sg_ws_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    sg_ws_end();
    if(s_dev_ready) {
        triada_subghz_set_preset(&s_dev, TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC);
        triada_subghz_set_band(&s_dev, s_band);
    }
}

static void sg_ws_change_freq(int delta) {
    s_ws_freq_idx = (s_ws_freq_idx + delta + SG_WS_FREQ_COUNT) % SG_WS_FREQ_COUNT;
    sg_ws_clear_list();
    sg_ws_begin();
}

static bool sg_ws_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(!s_dev_ready) return false;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(s_ws_count > 0 && s_ws_sel > 0) {
            s_ws_sel--;
            ui->dirty = true;
        }
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(s_ws_count > 0 && s_ws_sel < s_ws_count - 1) {
            s_ws_sel++;
            ui->dirty = true;
        }
        return true;
    }
    if(key == TRIADA_KEY_LEFT && ev == TRIADA_KEY_SHORT) {
        sg_ws_change_freq(-1);
        char msg[32];
        snprintf(msg, sizeof(msg), "%.3f MHz", (double)sg_ws_freq_hz() / 1000000.0);
        triada_ui_toast(ui, msg);
        ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_RIGHT && ev == TRIADA_KEY_SHORT) {
        sg_ws_change_freq(+1);
        char msg[32];
        snprintf(msg, sizeof(msg), "%.3f MHz", (double)sg_ws_freq_hz() / 1000000.0);
        triada_ui_toast(ui, msg);
        ui->dirty = true;
        return true;
    }
    return false;
}

static bool sg_ws_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    (void)ui;
    if(!s_dev_ready || !s_ws_recording) return false;
    bool need = false;
    if(s_ws_last_poll_ms == 0 || (now_ms - s_ws_last_poll_ms) >= SG_RX_POLL_MS) {
        s_ws_last_poll_ms = now_ms;
        bool ovf = false;
        size_t room = SG_RX_CAPTURE_MAX - s_ws_buf_count;
        if(room > 0) {
            size_t n = triada_subghz_record_poll(&s_dev, s_ws_buf + s_ws_buf_count, room, &ovf);
            if(n > 0) {
                s_ws_buf_count += n;
                s_ws_last_data_ms = now_ms;
            }
        } else {
            uint16_t junk[16];
            (void)triada_subghz_record_poll(&s_dev, junk, sizeof(junk) / sizeof(junk[0]), &ovf);
            ovf = true;
        }
        const bool full = (s_ws_buf_count >= SG_RX_CAPTURE_MAX);
        const bool quiet = (s_ws_buf_count >= SG_RX_MIN_PULSES) &&
                           ((now_ms - s_ws_last_data_ms) >= SG_RX_QUIET_MS);
        if((full || quiet || ovf) && s_ws_buf_count >= SG_RX_MIN_PULSES) {
            sg_ws_collect_t col;
            memset(&col, 0, sizeof(col));
            const size_t decoded = sg_weather_decode_auto(s_ws_buf, s_ws_buf_count, sg_ws_cb, &col);
            if(decoded > 0 && col.any) {
                sg_ws_add(&col.best, now_ms);
                need = true;
            }
            s_ws_buf_count = 0;
            s_ws_last_data_ms = now_ms;
        }
    }
    if(s_ws_rssi_ms == 0 || (now_ms - s_ws_rssi_ms) >= 250u) {
        s_ws_rssi_ms = now_ms;
        int8_t dbm = -120;
        if(triada_subghz_read_rssi(&s_dev, &dbm) && dbm != s_ws_rssi) {
            s_ws_rssi = dbm;
            need = true;
        }
    }
    if(s_ws_count == 0 || (now_ms - s_ws_last_ms) < 800u) {
        if((now_ms / 120u) != (s_ws_anim_ms / 120u)) {
            s_ws_anim_ms = now_ms;
            need = true;
        }
    }
    return need;
}

static void sg_ws_format_values(const triada_weather_reading_t* r, char out[24]) {
    char t[12] = "";
    char h[8] = "";
    if(r->has_temp) snprintf(t, sizeof(t), "%.1fC", (double)r->temp_c);
    if(r->has_humidity) snprintf(h, sizeof(h), "%u%%", (unsigned)r->humidity_pct);
    if(t[0] && h[0]) snprintf(out, 24, "%s %s", t, h);
    else if(t[0]) snprintf(out, 24, "%s", t);
    else if(h[0]) snprintf(out, 24, "%s", h);
    else snprintf(out, 24, "--");
}

static void sg_ws_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(!s_dev_ready) {
        const char* msg = "CC1101 not detected";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(msg, th->font_text)) / 2, r.y + r.h / 2 - 8,
                 msg, th->font_text, th->red);
        return;
    }
    sg_strip_draw(c, th, r, sg_ws_freq_hz(), TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC, s_ws_rssi);

    const int list_y = r.y + 31;
    const int detail_h = 17;
    const int avail = (r.y + r.h - detail_h) - list_y;
    int rows = avail / th->row_h;
    if(rows < 1) rows = 1;
    if(rows > 5) rows = 5;

    if(s_ws_count == 0) {
        const int cy = r.y + 58;
        char head[32];
        const int phase = (int)((ui_millis(ui) / 300u) % 4u);
        static const char* const dots[4] = {"", ".", "..", "..."};
        snprintf(head, sizeof(head), "Listening%s", dots[phase]);
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(head, th->font_title)) / 2, cy, head,
                 th->font_title, th->accent_hi);
        const char* l2 = "Waiting for a weather sensor...";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(l2, th->font_text)) / 2, cy + 28, l2,
                 th->font_text, th->dim);
        const char* l3 = "Oregon, LaCrosse, Acurite, Bresser and more";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(l3, th->font_text)) / 2, cy + 44, l3,
                 th->font_text, th->muted);
        const char* l4 = "Sensors report every 30-60 s";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(l4, th->font_text)) / 2, cy + 60, l4,
                 th->font_text, th->muted);
        return;
    }

    if(s_ws_sel < s_ws_top) s_ws_top = s_ws_sel;
    if(s_ws_sel >= s_ws_top + rows) s_ws_top = s_ws_sel - rows + 1;
    int max_top = s_ws_count - rows;
    if(max_top < 0) max_top = 0;
    if(s_ws_top > max_top) s_ws_top = max_top;
    if(s_ws_top < 0) s_ws_top = 0;

    const bool flashing = (ui_millis(ui) - s_ws_last_ms) < 750u;
    for(int i = 0; i < rows; i++) {
        const int idx = s_ws_top + i;
        if(idx >= s_ws_count) break;
        const int y = list_y + i * th->row_h;
        const bool sel = (idx == s_ws_sel);
        const sg_ws_item_t* it = &s_ws_items[idx];
        if(sel) {
            uint16_t fill = (idx == 0 && flashing) ? th->accent_hi : th->accent;
            gfx_fill_round_rect(c, 8, y, TRIADA_SCREEN_W - 24, th->row_h - 1, th->radius_row, fill);
        }
        const bool fresh = (ui_millis(ui) - it->last_ms) < 4000u;
        gfx_fill_rect(c, 15, y + th->row_h / 2 - 2, 5, 5,
                      sel ? th->text : (fresh ? th->green : th->accent_hi));
        char left[40], right[24];
        if(it->r.has_id)
            snprintf(left, sizeof(left), "%s %04lX", it->r.protocol, (unsigned long)it->r.id);
        else
            snprintf(left, sizeof(left), "%s", it->r.protocol);
        sg_ws_format_values(&it->r, right);
        const int rw = gfx_text_width(right, th->font_text);
        gfx_text(c, TRIADA_SCREEN_W - 18 - rw, y + 1, right, th->font_text, sel ? th->text : th->green);
        gfx_text_clip(c, 26, y + 1, TRIADA_SCREEN_W - 24 - 26 - rw - 8, left, th->font_text,
                      sel ? th->text : th->text);
    }

    if(s_ws_count > rows) {
        const int sx = TRIADA_SCREEN_W - 8;
        const int sh = rows * th->row_h;
        gfx_fill_round_rect(c, sx, list_y, 3, sh, 1, th->border);
        int th_h = sh * rows / s_ws_count;
        if(th_h < 8) th_h = 8;
        int ty = list_y + (max_top > 0 ? (sh - th_h) * s_ws_top / max_top : 0);
        gfx_fill_round_rect(c, sx, ty, 3, th_h, 1, th->accent);
    }

    /* Detail line for the selected sensor. */
    const sg_ws_item_t* sel = &s_ws_items[s_ws_sel];
    char info[80];
    int n = 0;
    if(sel->r.has_channel && n < (int)sizeof(info)) n += snprintf(info + n, sizeof(info) - (size_t)n, "CH %u  ", (unsigned)sel->r.channel);
    if(sel->r.has_battery_low && n < (int)sizeof(info))
        n += snprintf(info + n, sizeof(info) - (size_t)n, "%s  ", sel->r.battery_low ? "BAT LOW" : "BAT OK");
    if(n < (int)sizeof(info))
        n += snprintf(info + n, sizeof(info) - (size_t)n, "%ub  x%u", (unsigned)sel->r.bits, (unsigned)sel->count);
    const int dy = r.y + r.h - detail_h + 2;
    gfx_fill_round_rect(c, 8, dy - 2, TRIADA_SCREEN_W - 16, detail_h, 4, th->surface);
    gfx_text_clip(c, 14, dy, TRIADA_SCREEN_W - 28, info, th->font_text, th->dim);
}

static const TriadaScreenOps k_sg_ws_ops = {
    .name = "subghz-weather",
    .enter = sg_ws_enter,
    .exit = sg_ws_exit,
    .input = sg_ws_input,
    .draw = sg_ws_draw,
    .tick = sg_ws_tick,
};

static TriadaScreen k_sg_ws = {
    .ops = &k_sg_ws_ops,
    .title = "Read weather station",
    .hints = "SEL+UP/DW freq  hold UP back",
};

static TriadaScreen* sg_weather_screen(void) {
    return &k_sg_ws;
}

/* ------------------------------------------------------------------------- */
/* Analyzer (captured signal -> protocol / key / TE)                         */
/* ------------------------------------------------------------------------- */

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

static const triada_subghz_signal_t* s_an_src;

static void sg_analyzer_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    const triada_subghz_signal_t* src = s_an_next_src;
    s_an_next_src = NULL;
    if(!src && s_rx_item_count > 0 && s_rx_sel >= 0 && s_rx_sel < s_rx_item_count) {
        src = &s_rx_items[s_rx_sel].sig;
    }
    s_an_src = src;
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

    if(!s_an_src) {
        const char* l1 = "No captured signal";
        const char* l2 = "Receive one in Read / replay first";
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
        sg_fmt_key(buf, sizeof(buf), s_an.key_wide ? s_an.key64 : (uint64_t)s_an.key,
                   s_an.bit_count);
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
