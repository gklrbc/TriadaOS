/* Desktop screen: big clock, date, animated signal-wave logo, battery and SD widgets. */
#include "triada_ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t last_ms;
} DesktopState;

static DesktopState s_state;

static const char* const k_wday[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char* const k_mon[12] =
    {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

/* Live RF-burst waveform: a spindle-shaped carrier whose amplitude envelope and
 * phase animate with time. Drawn across the logo area above the wordmark. */
static void draw_logo_wave(TriadaUi* ui, TriadaCanvas* c, const TriadaTheme* th, TriadaRect r) {
    const int x0 = 168, x1 = 312;
    const int cy = r.y + 33;
    const float pi = 3.14159265f;
    float t = (float)ui_millis(ui) / 1000.0f;

    /* faint centre line + edge ticks */
    gfx_hline(c, x0, cy, x1 - x0, th->accent_lo);
    gfx_vline(c, x0 - 3, cy - 4, 9, th->border);
    gfx_vline(c, x1 + 3, cy - 4, 9, th->border);

    int prev_x = x0;
    int prev_y = cy;
    for(int x = x0; x <= x1; x++) {
        float u = (float)(x - x0) / (float)(x1 - x0); /* 0..1 */
        float env = sinf(pi * u); /* spindle envelope, zero at the ends */
        float phase = 2.0f * pi * (t * 1.7f + u * 2.1f);
        float yf = (float)cy + env * 17.0f * sinf(phase) +
                   2.5f * sinf(phase * 1.9f + 1.3f) * (0.25f + 0.75f * env);
        int y = (int)(yf + (yf >= 0.0f ? 0.5f : -0.5f));
        if(y < cy - 21) y = cy - 21;
        if(y > cy + 21) y = cy + 21;
        uint16_t col = env > 0.72f ? th->accent_hi : (env > 0.22f ? th->accent : th->accent_lo);
        if(x > x0) gfx_line(c, prev_x, prev_y, x, y, col);
        prev_x = x;
        prev_y = y;
    }

    /* bright "carrier" dot riding the wave at the centre */
    {
        float phase = 2.0f * pi * (t * 1.7f + 0.5f * 2.1f);
        float yf = (float)cy + 17.0f * sinf(phase) + 2.5f * sinf(phase * 1.9f + 1.3f);
        int y = (int)(yf + (yf >= 0.0f ? 0.5f : -0.5f));
        gfx_fill_round_rect(c, 240 - 4, y - 4, 8, 8, 4, th->accent_hi);
        gfx_fill_round_rect(c, 240 - 2, y - 2, 4, 4, 2, th->text);
    }
}

static void desktop_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    s_state.last_ms = 0;
}

static bool desktop_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        ui_push(ui, scr_menu_get(), +1);
        return true;
    }
    return false;
}

static void desktop_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int W = TRIADA_SCREEN_W;

    TriadaDateTime dt;
    memset(&dt, 0, sizeof(dt));
    if(ui->p.get_datetime) ui->p.get_datetime(ui->p.ctx, &dt);

    /* big clock */
    char clock[16];
    if(dt.valid)
        snprintf(clock, sizeof(clock), "%02d:%02d", dt.hour, dt.min);
    else
        snprintf(clock, sizeof(clock), "--:--");
    gfx_text(c, 14, r.y + 6, clock, th->font_clock, th->text);

    /* date */
    char date[32];
    if(dt.valid) {
        int wd = dt.wday < 0 ? 0 : (dt.wday > 6 ? 6 : dt.wday);
        int mo = dt.mon < 1 ? 1 : (dt.mon > 12 ? 12 : dt.mon);
        snprintf(date, sizeof(date), "%s, %s %d", k_wday[wd], k_mon[mo - 1], dt.day);
    } else {
        snprintf(date, sizeof(date), "waiting for time");
    }
    gfx_text(c, 16, r.y + 56, date, th->font_text, th->dim);

    /* animated logo: live signal waveform + wordmark */
    {
        draw_logo_wave(ui, c, th, r);
        const char* brand = "TriadaOS";
        int bw = gfx_text_width(brand, th->font_title);
        gfx_text(c, 240 - bw / 2, r.y + 64, brand, th->font_title, th->text);
    }

    /* battery widget */
    {
        int pct = -1;
        float volts = 0.0f;
        bool charging = false;
        ui_get_battery(ui, &pct, &volts, &charging);
        const int wx = 14, wy = r.y + 86, ww = 140, wh = 34;
        gfx_fill_round_rect(c, wx, wy, ww, wh, th->radius, th->surface);
        gfx_round_frame(c, wx, wy, ww, wh, th->radius, th->border);
        uint16_t col = pct >= 0 ? ui_battery_color(th, pct) : th->muted;
        gfx_round_frame(c, wx + 10, wy + 10, 46, 15, 3, th->dim);
        gfx_fill_rect(c, wx + 56, wy + 14, 3, 7, th->dim);
        if(pct > 0) {
            int fill = (pct > 100 ? 100 : pct) * 40 / 100;
            if(fill < 1) fill = 1;
            gfx_fill_round_rect(c, wx + 13, wy + 13, fill, 9, 2, col);
        }
        char buf[16];
        if(pct >= 0)
            snprintf(buf, sizeof(buf), "%d%%", pct);
        else
            snprintf(buf, sizeof(buf), "--%%");
        gfx_text(c, wx + 68, wy + 6, buf, th->font_title, col);
        if(charging) gfx_text(c, wx + 118, wy + 11, "+", th->font_text, th->green);
    }

    /* SD widget */
    {
        TriadaSdInfo sd;
        memset(&sd, 0, sizeof(sd));
        bool ok = ui->p.get_sd_info ? ui->p.get_sd_info(ui->p.ctx, &sd) : false;
        const int wx = W - 154, wy = r.y + 86, ww = 140, wh = 34;
        gfx_fill_round_rect(c, wx, wy, ww, wh, th->radius, th->surface);
        gfx_round_frame(c, wx, wy, ww, wh, th->radius, th->border);
        char buf[40];
        if(ok && sd.present) {
            uint32_t tenths = (sd.free_mb * 10u + 512u) / 1024u;
            uint32_t tot = (sd.total_mb + 512u) / 1024u;
            snprintf(buf, sizeof(buf), "SD %lu.%lu / %luGB", (unsigned long)(tenths / 10u),
                     (unsigned long)(tenths % 10u), (unsigned long)tot);
            gfx_text(c, wx + 12, wy + 10, buf, th->font_text, th->text);
        } else {
            gfx_text(c, wx + 12, wy + 10, "SD  no card", th->font_text, th->yellow);
        }
    }
}

static bool desktop_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    if(ui->anim_active || ui->confirm_active) return false;
    if(now_ms - s_state.last_ms >= 45u) {
        s_state.last_ms = now_ms;
        return true;
    }
    return false;
}

static const TriadaScreenOps k_desktop_ops = {
    .name = "desktop",
    .enter = desktop_enter,
    .input = desktop_input,
    .draw = desktop_draw,
    .tick = desktop_tick,
};

static TriadaScreen k_desktop = {
    .ops = &k_desktop_ops,
    .title = "TriadaOS",
    .hints = "SEL open menu",
    .state = &s_state,
};

TriadaScreen* scr_desktop_get(void) {
    return &k_desktop;
}
