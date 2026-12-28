#include "triada_ui_internal.h"

#include <string.h>

void ui_list_init(TriadaList* l, int count, int rows) {
    l->sel = 0;
    l->top = 0;
    l->count = count;
    l->rows = rows < 1 ? 1 : rows;
}

bool ui_list_move(TriadaList* l, int delta, bool wrap) {
    int s = l->sel + delta;
    if(l->count <= 0) return false;
    if(wrap) {
        while(s < 0) s += l->count;
        while(s >= l->count) s -= l->count;
    } else {
        if(s < 0) s = 0;
        if(s >= l->count) s = l->count - 1;
    }
    bool moved = (s != l->sel);
    l->sel = s;
    ui_list_fix(l);
    return moved;
}

void ui_list_fix(TriadaList* l) {
    if(l->rows < 1) l->rows = 1;
    if(l->sel < 0) l->sel = 0;
    if(l->sel >= l->count) l->sel = l->count > 0 ? l->count - 1 : 0;
    if(l->sel < l->top) l->top = l->sel;
    if(l->sel >= l->top + l->rows) l->top = l->sel - l->rows + 1;
    int max_top = l->count - l->rows;
    if(max_top < 0) max_top = 0;
    if(l->top > max_top) l->top = max_top;
    if(l->top < 0) l->top = 0;
}

static void draw_scrollbar(
    TriadaCanvas* c,
    const TriadaTheme* th,
    TriadaRect area,
    const TriadaList* l) {
    if(l->count <= l->rows) return;
    int x = area.x + area.w - 5;
    int y = area.y;
    int h = l->rows * th->row_h;
    gfx_fill_round_rect(c, x, y, 3, h, 1, th->border);
    int th_h = h * l->rows / l->count;
    if(th_h < 8) th_h = 8;
    int max_top = l->count - l->rows;
    int ty = y + (max_top > 0 ? (h - th_h) * l->top / max_top : 0);
    gfx_fill_round_rect(c, x, ty, 3, th_h, 1, th->accent);
}

void ui_list_draw(
    TriadaCanvas* c,
    const TriadaTheme* th,
    TriadaRect area,
    const TriadaList* l,
    TriadaListRowFn row_fn,
    void* ctx) {
    if(!row_fn) return;
    int row_h = th->row_h;
    int box_x = area.x + 5;
    int box_w = area.w - 12;
    for(int r = 0; r < l->rows; r++) {
        int idx = l->top + r;
        if(idx >= l->count) break;
        int y = area.y + r * row_h;
        bool sel = (idx == l->sel);
        char label[48];
        char value[64];
        label[0] = '\0';
        value[0] = '\0';
        uint16_t vcol = th->accent_hi;
        row_fn(ctx, idx, sel, label, sizeof(label), value, sizeof(value), &vcol);
        if(sel) {
            gfx_fill_round_rect(c, box_x, y, box_w, row_h - 1, th->radius_row, th->accent);
        }
        if(value[0]) {
            int vw = gfx_text_width(value, th->font_text);
            uint16_t col = sel ? th->text : vcol;
            gfx_text(c, area.x + area.w - 14 - vw, y, value, th->font_text, col);
            int lw = box_w - 26 - vw - 6;
            if(lw < 8) lw = 8;
            gfx_text_clip(c, area.x + 14, y, lw, label, th->font_text, th->text);
        } else {
            gfx_text_clip(c, area.x + 14, y, box_w - 26, label, th->font_text, th->text);
        }
    }
    draw_scrollbar(c, th, area, l);
}
