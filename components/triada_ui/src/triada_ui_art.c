/* Shared brand artwork: the Triada emblem (three orbiting arc segments around
 * a T monogram) used by the desktop logo and the animated boot splash. */

#include "triada_ui_internal.h"

#include <math.h>
#include <stdio.h>

void ui_draw_emblem(TriadaCanvas* c, const TriadaTheme* th, int cx, int cy, float rot, float radius) {
    const float two_pi = 6.2831853f;
    const float seg = two_pi / 3.0f;
    const float gap = 0.30f; /* half-gap between arcs, radians */
    const float r_out = radius;
    const float r_in = radius * (20.0f / 24.5f);
    const float ri2 = r_in * r_in;
    const float ro2 = r_out * r_out;
    const uint16_t cols[3] = {th->accent_hi, th->accent, gfx_mix(th->accent, th->accent_lo, 130)};

    int R = (int)(r_out + 1.0f);
    for(int dy = -R; dy <= R; dy++) {
        for(int dx = -R; dx <= R; dx++) {
            float d2 = (float)(dx * dx + dy * dy);
            if(d2 < ri2 || d2 > ro2) continue;
            float a = atan2f((float)dy, (float)dx) - rot;
            while(a < 0.0f) a += two_pi;
            int s = (int)(a / seg);
            if(s > 2) s = 2;
            float local = a - (float)s * seg;
            if(local < gap || local > seg - gap) continue;
            gfx_pixel(c, cx + dx, cy + dy, cols[s]);
        }
    }

    /* small compass ticks around the ring */
    const int tick = (int)(r_out + 4.5f);
    static const int hx[4] = {0, 1, 0, -1};
    static const int hy[4] = {-1, 0, 1, 0};
    for(int i = 0; i < 4; i++) {
        gfx_fill_rect(c, cx + hx[i] * tick - 1, cy + hy[i] * tick - 1, 3, 3, th->border);
    }

    /* centre monogram "T", scaled with the ring */
    const float s = radius / 24.5f;
    int bw = (int)(16.0f * s + 0.5f);
    int bh = (int)(4.0f * s + 0.5f);
    int sw = (int)(4.0f * s + 0.5f);
    int sh = (int)(18.0f * s + 0.5f);
    if(bw < 8) bw = 8;
    if(bh < 2) bh = 2;
    if(sw < 2) sw = 2;
    if(sh < 8) sh = 8;
    int r1 = bh / 2;
    if(r1 < 1) r1 = 1;
    int r2 = sw / 2;
    if(r2 < 1) r2 = 1;
    gfx_fill_round_rect(c, cx - bw / 2, cy - (int)(11.0f * s + 0.5f), bw, bh, r1, th->text);
    gfx_fill_round_rect(c, cx - sw / 2, cy - (int)(8.0f * s + 0.5f), sw, sh, r2, th->accent_hi);
}

void triada_ui_draw_splash(TriadaCanvas* c, uint32_t t_ms, const TriadaTheme* th, const char* version) {
    if(!c) return;
    if(!th) th = &triada_theme_dark_blue;
    gfx_clear(c, th->bg);

    const float t = (float)t_ms / 1000.0f;
    /* emblem drops in slightly while spinning up */
    float p_in = t_ms < 350u ? (float)t_ms / 350.0f : 1.0f;
    float spin = t * 1.8f + (1.0f - p_in) * (1.0f - p_in) * 2.5f;
    int cy = 64 - (int)((1.0f - p_in) * 8.0f);
    ui_draw_emblem(c, th, 160, cy, spin, 34.0f);

    const char* brand = "TriadaOS";
    int bw = gfx_text_width(brand, th->font_title);
    gfx_text(c, 160 - bw / 2, 108, brand, th->font_title, th->text);

    if(version && version[0]) {
        int vw = gfx_text_width(version, th->font_text);
        gfx_text(c, 160 - vw / 2, 132, version, th->font_text, th->dim);
    }

    /* boot progress bar */
    const uint32_t dur = 1400u;
    uint32_t p = t_ms >= dur ? 1000u : (t_ms * 1000u) / dur;
    const int bx = 60, by = 153, bwid = 200;
    gfx_fill_rect(c, bx, by, bwid, 2, th->border);
    int fill = (int)((bwid * p) / 1000u);
    if(fill > 0) gfx_fill_rect(c, bx, by, fill, 2, th->accent_hi);
}
