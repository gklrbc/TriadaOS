/* Desktop screen: flat typographic layout — big clock + date on the left,
 * framed pixel logo on the right, thin battery / SD bars below. Optional
 * user wallpaper (pre-dimmed by the platform) stays behind everything. */
#include "triada_ui_internal.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t last_ms;
} DesktopState;

static DesktopState s_state;

static const char* const k_wday[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char* const k_mon[12] =
    {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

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

static void draw_bar(TriadaCanvas* c, int x, int y, int w, int h, int fill_pct, uint16_t bg,
                     uint16_t fill) {
    gfx_fill_rect(c, x, y, w, h, bg);
    int fw = (w * (fill_pct < 0 ? 0 : (fill_pct > 100 ? 100 : fill_pct))) / 100;
    if(fw > 0) gfx_fill_rect(c, x, y, fw, h, fill);
}

static void desktop_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int W = TRIADA_SCREEN_W;

    /* optional custom wallpaper, else plain theme background */
    const uint16_t* wall = ui->p.get_wallpaper ? ui->p.get_wallpaper(ui->p.ctx) : NULL;
    if(wall) {
        memcpy(c->fb, wall, (size_t)c->w * c->h * sizeof(uint16_t));
    } else {
        gfx_clear(c, th->bg);
    }

    TriadaDateTime dt;
    memset(&dt, 0, sizeof(dt));
    if(ui->p.get_datetime) ui->p.get_datetime(ui->p.ctx, &dt);

    /* clock */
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
    gfx_text(c, 16, r.y + 58, date, th->font_text, th->dim);

    /* framed pixel logo + wordmark (right) */
    ui_draw_pixel_logo(c, 262, r.y + 8, 1, th->accent, th->text);
    {
        const char* brand = "TriadaOS";
        int bw = gfx_text_width(brand, th->font_text);
        gfx_text(c, 273 - bw / 2, r.y + 40, brand, th->font_text, th->text);
    }

    /* thin divider */
    gfx_hline(c, 14, r.y + 82, W - 28, th->border);

    /* battery block (flat text + thin bar) */
    {
        int pct = -1;
        float volts = 0.0f;
        bool charging = false;
        ui_get_battery(ui, &pct, &volts, &charging);
        const int x = 14, ty = r.y + 91, by = r.y + 111;
        uint16_t col = pct >= 0 ? ui_battery_color(th, pct) : th->muted;

        gfx_text(c, x, ty, "BAT", th->font_text, th->dim);
        char buf[24];
        if(pct >= 0)
            snprintf(buf, sizeof(buf), "%d%%", pct);
        else
            snprintf(buf, sizeof(buf), "--%%");
        gfx_text(c, x + 36, ty, buf, th->font_text, col);
        int vx = x + 36 + gfx_text_width(buf, th->font_text) + 8;
        if(charging) {
            gfx_text(c, vx, ty, "CHG", th->font_text, th->green);
        } else if(volts > 0.0f) {
            snprintf(buf, sizeof(buf), "%.2fV", (double)volts);
            gfx_text(c, vx, ty, buf, th->font_text, th->dim);
        }
        draw_bar(c, x, by, 138, 4, pct < 0 ? 0 : pct, th->border, col);
    }

    /* SD block */
    {
        TriadaSdInfo sd;
        memset(&sd, 0, sizeof(sd));
        bool ok = ui->p.get_sd_info ? ui->p.get_sd_info(ui->p.ctx, &sd) : false;
        const int x = 168, ty = r.y + 91, by = r.y + 111;
        gfx_text(c, x, ty, "SD", th->font_text, th->dim);
        char buf[32];
        if(ok && sd.present) {
            uint32_t tenths = (sd.free_mb * 10u + 512u) / 1024u;
            snprintf(buf, sizeof(buf), "%lu.%luG free", (unsigned long)(tenths / 10u),
                     (unsigned long)(tenths % 10u));
            gfx_text(c, x + 28, ty, buf, th->font_text, th->text);
            int used_pct = sd.total_mb > 0 ? (int)(100u - (uint32_t)((uint64_t)sd.free_mb * 100u / sd.total_mb)) : 0;
            draw_bar(c, x, by, 138, 4, 100 - used_pct, th->border, th->accent);
        } else {
            snprintf(buf, sizeof(buf), "no card");
            gfx_text(c, x + 28, ty, buf, th->font_text, th->yellow);
            draw_bar(c, x, by, 138, 4, 0, th->border, th->accent);
        }
    }
}

static bool desktop_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    (void)now_ms;
    /* the clock only changes once a minute; the core repaints on minute change */
    (void)ui;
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
