/* Application menu screen: scrollable list with a vector icon per app. */
#include "triada_ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define MENU_ANIM_MS 140u

typedef struct {
    TriadaList list;
    float sel_f, top_f; /* animated selection / scroll position (in rows) */
    float sel0, top0; /* animation start values */
    uint32_t anim_start;
    bool anim;
} MenuState;

static MenuState s_state;

static const TriadaAppId k_order[TRIADA_APP_COUNT] = {
    TRIADA_APP_SUBGHZ,
    TRIADA_APP_NRF24,
    TRIADA_APP_WIFI,
    TRIADA_APP_BLE,
    TRIADA_APP_IR,
    TRIADA_APP_FILES,
    TRIADA_APP_SYSTEM,
    TRIADA_APP_SELFTEST,
};

static int menu_rows(const TriadaUi* ui) {
    int rows = ui->settings.list_rows;
    if(rows < 4) rows = 4;
    if(rows > 8) rows = 8;
    return rows;
}

/* ---- 16x16 vector icons (x,y = top-left, centre (x+8, y+8)) ---- */

static void draw_arc_px(TriadaCanvas* c, int cx, int cy, float r, float a0_deg, float a1_deg,
                        uint16_t col) {
    /* sample the arc; 16 px icons need only a handful of pixels */
    int steps = (int)((a1_deg - a0_deg) * r * 0.35f) + 2;
    if(steps < 4) steps = 4;
    for(int i = 0; i <= steps; i++) {
        float a = (a0_deg + (a1_deg - a0_deg) * (float)i / (float)steps) * 0.0174533f;
        int px = cx + (int)(cosf(a) * r + 0.5f);
        int py = cy + (int)(sinf(a) * r + 0.5f);
        gfx_pixel(c, px, py, col);
        gfx_pixel(c, px + 1, py, col);
    }
}

static void draw_app_icon(TriadaCanvas* c, TriadaAppId app, int x, int y, uint16_t col) {
    const int cx = x + 8, cy = y + 8;
    switch(app) {
    case TRIADA_APP_SUBGHZ:
        /* antenna mast with signal arcs on both sides */
        gfx_vline(c, cx, cy - 2, 9, col);
        gfx_vline(c, cx - 1, cy + 7, 2, col);
        gfx_vline(c, cx + 1, cy + 7, 2, col);
        gfx_fill_rect(c, cx - 1, cy - 5, 3, 3, col);
        draw_arc_px(c, cx, cy - 4, 4.5f, -50.0f, 50.0f, col);
        draw_arc_px(c, cx, cy - 4, 4.5f, 130.0f, 230.0f, col);
        draw_arc_px(c, cx, cy - 4, 7.5f, -40.0f, 40.0f, col);
        draw_arc_px(c, cx, cy - 4, 7.5f, 140.0f, 220.0f, col);
        break;
    case TRIADA_APP_NRF24:
        /* chip package with pins */
        gfx_round_frame(c, x + 4, y + 4, 9, 9, 2, col);
        gfx_fill_rect(c, cx - 2, cy - 2, 4, 4, col);
        for(int i = 0; i < 3; i++) {
            int px = x + 6 + i * 3;
            gfx_vline(c, px, y + 1, 3, col);
            gfx_vline(c, px, y + 13, 2, col);
        }
        break;
    case TRIADA_APP_WIFI:
        gfx_fill_rect(c, cx - 1, cy + 4, 3, 3, col);
        draw_arc_px(c, cx, cy + 6, 5.0f, -135.0f, -45.0f, col);
        draw_arc_px(c, cx, cy + 6, 9.0f, -135.0f, -45.0f, col);
        draw_arc_px(c, cx, cy + 6, 13.0f, -135.0f, -45.0f, col);
        break;
    case TRIADA_APP_BLE:
        /* Bluetooth rune */
        gfx_vline(c, cx, y + 2, 13, col);
        gfx_line(c, cx, y + 2, cx + 4, y + 5, col);
        gfx_line(c, cx + 4, y + 5, cx - 3, y + 11, col);
        gfx_line(c, cx - 3, y + 5, cx + 4, y + 11, col);
        gfx_line(c, cx + 4, y + 11, cx, y + 14, col);
        break;
    case TRIADA_APP_IR:
        /* LED with emitted rays */
        gfx_fill_round_rect(c, x + 2, y + 5, 5, 7, 2, col);
        gfx_vline(c, x + 9, y + 5, 1, col);
        gfx_vline(c, x + 11, y + 4, 3, col);
        gfx_vline(c, x + 13, y + 3, 5, col);
        gfx_hline(c, x + 9, y + 9, 5, col);
        gfx_vline(c, x + 9, y + 12, 1, col);
        gfx_vline(c, x + 11, y + 11, 3, col);
        gfx_vline(c, x + 13, y + 10, 5, col);
        break;
    case TRIADA_APP_FILES:
        /* folder */
        gfx_fill_round_rect(c, x + 2, y + 4, 6, 3, 1, col);
        gfx_fill_round_rect(c, x + 2, y + 6, 12, 8, 2, col);
        gfx_hline(c, x + 4, y + 9, 8, 0x0000);
        break;
    case TRIADA_APP_SYSTEM:
        /* sliders */
        for(int i = 0; i < 3; i++) {
            int ly = y + 4 + i * 4;
            gfx_hline(c, x + 2, ly, 12, col);
            int kx = x + (i == 0 ? 5 : (i == 1 ? 10 : 7));
            gfx_fill_round_rect(c, kx, ly - 1, 3, 4, 1, col);
        }
        break;
    default:
        /* heartbeat / self-test pulse */
        gfx_hline(c, x + 1, cy, 3, col);
        gfx_line(c, x + 4, cy, x + 6, cy - 4, col);
        gfx_line(c, x + 6, cy - 4, x + 8, cy + 4, col);
        gfx_line(c, x + 8, cy + 4, x + 10, cy - 2, col);
        gfx_line(c, x + 10, cy - 2, x + 11, cy, col);
        gfx_hline(c, x + 11, cy, 4, col);
        break;
    }
}

static void menu_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    int rows = menu_rows(ui);
    if(s_state.list.count != TRIADA_APP_COUNT || s_state.list.rows != rows) {
        int sel = s_state.list.sel;
        int top = s_state.list.top;
        ui_list_init(&s_state.list, TRIADA_APP_COUNT, rows);
        s_state.list.sel = sel;
        s_state.list.top = top;
        ui_list_fix(&s_state.list);
    }
    s_state.sel_f = s_state.sel0 = (float)s_state.list.sel;
    s_state.top_f = s_state.top0 = (float)s_state.list.top;
    s_state.anim = false;
}

static void menu_start_anim(TriadaUi* ui) {
    s_state.sel0 = s_state.sel_f;
    s_state.top0 = s_state.top_f;
    s_state.anim_start = ui_millis(ui);
    s_state.anim = true;
}

static bool menu_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) {
        if(key == TRIADA_KEY_UP) {
            if(ui_list_move(&s_state.list, -1, false)) {
                menu_start_anim(ui);
                ui->dirty = true;
            }
            return true;
        }
        if(key == TRIADA_KEY_DOWN) {
            if(ui_list_move(&s_state.list, +1, false)) {
                menu_start_anim(ui);
                ui->dirty = true;
            }
            return true;
        }
        if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
            TriadaAppId app = k_order[s_state.list.sel];
            ui_push(ui, triada_ui_app_screen(app), +1);
            return true;
        }
    }
    return false;
}

static bool menu_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    if(!s_state.anim) return false;
    uint32_t el = now_ms - s_state.anim_start;
    float p = el >= MENU_ANIM_MS ? 1.0f : (float)el / (float)MENU_ANIM_MS;
    float inv = 1.0f - p;
    float e = 1.0f - inv * inv * inv; /* ease-out cubic */
    float sel_t = (float)s_state.list.sel;
    float top_t = (float)s_state.list.top;
    s_state.sel_f = s_state.sel0 + (sel_t - s_state.sel0) * e;
    s_state.top_f = s_state.top0 + (top_t - s_state.top0) * e;
    if(p >= 1.0f) {
        s_state.sel_f = sel_t;
        s_state.top_f = top_t;
        s_state.anim = false;
    }
    return true;
}

static void menu_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int row_h = th->row_h;
    const float top_f = s_state.top_f;
    const float sel_f = s_state.sel_f;
    const int rows = s_state.list.rows;
    const int area_top = r.y;
    const int area_bot = r.y + rows * row_h;
    const int total_rows = TRIADA_APP_COUNT;

    /* selection highlight (slides smoothly between rows) */
    {
        float yf = (float)r.y + (sel_f - top_f) * (float)row_h;
        int y = (int)(yf + 0.5f);
        if(y >= area_top && y + row_h <= area_bot + 1) {
            gfx_fill_round_rect(c, 5, y, TRIADA_SCREEN_W - 12, row_h - 1, th->radius_row, th->accent);
        }
    }

    /* rows, scrolled by top_f (only fully visible rows are drawn) */
    for(int idx = 0; idx < total_rows; idx++) {
        float yf = (float)r.y + ((float)idx - top_f) * (float)row_h;
        if(yf < (float)area_top - 0.5f || yf + (float)row_h > (float)area_bot + 0.5f) continue;
        int y = (int)(yf + 0.5f);
        bool sel = (idx == s_state.list.sel);
        draw_app_icon(c, k_order[idx], 9, y, sel ? th->text : th->accent_hi);
        gfx_text_clip(c, 31, y, TRIADA_SCREEN_W - 70, triada_ui_app_title(k_order[idx]),
                      th->font_text, th->text);
        /* chevron ">" */
        int ax = TRIADA_SCREEN_W - 16;
        uint16_t ac = sel ? th->text : th->dim;
        gfx_vline(c, ax, y + 5, 1, ac);
        gfx_vline(c, ax + 1, y + 6, 1, ac);
        gfx_vline(c, ax + 2, y + 7, 2, ac);
        gfx_vline(c, ax + 1, y + 9, 1, ac);
        gfx_vline(c, ax, y + 10, 1, ac);
    }

    /* scrollbar when the list is longer than the page */
    if(s_state.list.count > rows) {
        int x = TRIADA_SCREEN_W - 4;
        int h = rows * row_h;
        gfx_fill_round_rect(c, x, r.y, 3, h, 1, th->border);
        int th_h = h * rows / s_state.list.count;
        if(th_h < 8) th_h = 8;
        int max_top = s_state.list.count - rows;
        float tyf = (float)r.y + (max_top > 0 ? (float)(h - th_h) * top_f / (float)max_top : 0.0f);
        gfx_fill_round_rect(c, x, (int)(tyf + 0.5f), 3, th_h, 1, th->accent);
    }
}

static const TriadaScreenOps k_menu_ops = {
    .name = "menu",
    .enter = menu_enter,
    .input = menu_input,
    .draw = menu_draw,
    .tick = menu_tick,
};

static TriadaScreen k_menu = {
    .ops = &k_menu_ops,
    .title = "Applications",
    .hints = "UP/DW move   SEL open   hold UP back",
    .state = &s_state,
};

TriadaScreen* scr_menu_get(void) {
    return &k_menu;
}
