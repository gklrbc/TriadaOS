/* Brand artwork: framed pixel "T" logo (1 px per unit, scalable) shared by
 * the desktop and the boot splash. */

#include "triada_ui_internal.h"

#include <string.h>

void ui_draw_pixel_logo(TriadaCanvas* c, int x, int y, int scale, uint16_t frame_col,
                        uint16_t glyph_col) {
    if(!c) return;
    int s = scale < 1 ? 1 : scale;
    int size = 22 * s;
    gfx_round_frame(c, x, y, size, size, 4 * s, frame_col);
    /* bold T monogram: top bar 12x3, stem 4x10 (in logo units) */
    gfx_fill_rect(c, x + 5 * s, y + 5 * s, 12 * s, 3 * s, glyph_col);
    gfx_fill_rect(c, x + 9 * s, y + 8 * s, 4 * s, 10 * s, glyph_col);
}

void triada_ui_draw_splash(TriadaCanvas* c, uint32_t t_ms, const TriadaTheme* th,
                           const char* version) {
    if(!c) return;
    if(!th) th = &triada_theme_dark_blue;
    gfx_clear(c, th->bg);

    /* logo fades in from the background over the first 320 ms */
    uint32_t p = t_ms >= 320u ? 255u : (t_ms * 255u) / 320u;
    uint16_t frame_col = gfx_mix(th->bg, th->accent, (uint8_t)p);
    uint16_t glyph_col = gfx_mix(th->bg, th->text, (uint8_t)p);
    ui_draw_pixel_logo(c, 160 - 22, 30, 2, frame_col, glyph_col);

    if(p >= 200u) {
        uint8_t tp = (uint8_t)((p - 200u) * 255u / 55u);
        const char* brand = "TriadaOS";
        int bw = gfx_text_width(brand, th->font_title);
        gfx_text(c, 160 - bw / 2, 90, brand, th->font_title, gfx_mix(th->bg, th->text, tp));
        if(version && version[0]) {
            int vw = gfx_text_width(version, th->font_text);
            gfx_text(c, 160 - vw / 2, 116, version, th->font_text, gfx_mix(th->bg, th->dim, tp));
        }
    }

    /* thin boot progress line */
    const uint32_t dur = 1400u;
    uint32_t prog = t_ms >= dur ? 1000u : (t_ms * 1000u) / dur;
    const int bx = 110, by = 151, bwid = 100;
    gfx_fill_rect(c, bx, by, bwid, 2, th->border);
    int fill = (int)((bwid * prog) / 1000u);
    if(fill > 0) gfx_fill_rect(c, bx, by, fill, 2, th->accent_hi);
}
