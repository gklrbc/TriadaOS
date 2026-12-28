#include "triada_gfx.h"

#include <string.h>

static const TriadaGfxFont* gfx_get_font(TriadaFontId id) {
    switch(id) {
    case TRIADA_FONT_MEDIUM:
        return &triada_gfx_font_medium;
    case TRIADA_FONT_BIG:
        return &triada_gfx_font_big;
    case TRIADA_FONT_SMALL:
    default:
        return &triada_gfx_font_small;
    }
}

void gfx_init(TriadaCanvas* c, uint16_t* fb, int w, int h) {
    c->fb = fb;
    c->w = w;
    c->h = h;
}

void gfx_clear(TriadaCanvas* c, uint16_t color) {
    if(!c || !c->fb) return;
    int n = c->w * c->h;
    for(int i = 0; i < n; i++) c->fb[i] = color;
}

void gfx_pixel(TriadaCanvas* c, int x, int y, uint16_t color) {
    if(!c || !c->fb) return;
    if(x < 0 || y < 0 || x >= c->w || y >= c->h) return;
    c->fb[y * c->w + x] = color;
}

void gfx_fill_rect(TriadaCanvas* c, int x, int y, int w, int h, uint16_t color) {
    if(!c || !c->fb || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w;
    int y1 = y + h;
    if(x1 > c->w) x1 = c->w;
    if(y1 > c->h) y1 = c->h;
    if(x0 >= x1 || y0 >= y1) return;
    for(int yy = y0; yy < y1; yy++) {
        uint16_t* row = &c->fb[yy * c->w];
        for(int xx = x0; xx < x1; xx++) row[xx] = color;
    }
}

void gfx_frame(TriadaCanvas* c, int x, int y, int w, int h, uint16_t color) {
    if(w <= 0 || h <= 0) return;
    gfx_hline(c, x, y, w, color);
    gfx_hline(c, x, y + h - 1, w, color);
    gfx_vline(c, x, y, h, color);
    gfx_vline(c, x + w - 1, y, h, color);
}

void gfx_hline(TriadaCanvas* c, int x, int y, int w, uint16_t color) {
    gfx_fill_rect(c, x, y, w, 1, color);
}

void gfx_vline(TriadaCanvas* c, int x, int y, int h, uint16_t color) {
    gfx_fill_rect(c, x, y, 1, h, color);
}

void gfx_fill_round_rect(TriadaCanvas* c, int x, int y, int w, int h, int r, uint16_t color) {
    if(w <= 0 || h <= 0) return;
    if(r <= 0) {
        gfx_fill_rect(c, x, y, w, h, color);
        return;
    }
    if(r > w / 2) r = w / 2;
    if(r > h / 2) r = h / 2;
    /* body without corners */
    gfx_fill_rect(c, x, y + r, w, h - 2 * r, color);
    gfx_fill_rect(c, x + r, y, w - 2 * r, r, color);
    gfx_fill_rect(c, x + r, y + h - r, w - 2 * r, r, color);
    /* corner circles */
    for(int cy = 0; cy < r; cy++) {
        for(int cx = 0; cx < r; cx++) {
            int dx = r - 1 - cx;
            int dy = r - 1 - cy;
            if(dx * dx + dy * dy <= (r - 1) * (r - 1) + r) {
                gfx_pixel(c, x + cx, y + cy, color);
                gfx_pixel(c, x + w - 1 - cx, y + cy, color);
                gfx_pixel(c, x + cx, y + h - 1 - cy, color);
                gfx_pixel(c, x + w - 1 - cx, y + h - 1 - cy, color);
            }
        }
    }
}

void gfx_round_frame(TriadaCanvas* c, int x, int y, int w, int h, int r, uint16_t color) {
    if(w <= 0 || h <= 0) return;
    if(r <= 0) {
        gfx_frame(c, x, y, w, h, color);
        return;
    }
    if(r > w / 2) r = w / 2;
    if(r > h / 2) r = h / 2;
    gfx_hline(c, x + r, y, w - 2 * r, color);
    gfx_hline(c, x + r, y + h - 1, w - 2 * r, color);
    gfx_vline(c, x, y + r, h - 2 * r, color);
    gfx_vline(c, x + w - 1, y + r, h - 2 * r, color);
    /* corner arcs: pixel on the rounded boundary */
    for(int cy = 0; cy < r; cy++) {
        for(int cx = 0; cx < r; cx++) {
            int dx = r - 1 - cx;
            int dy = r - 1 - cy;
            int d2 = dx * dx + dy * dy;
            if(d2 <= (r - 1) * (r - 1) + r && d2 >= (r - 2) * (r - 2)) {
                gfx_pixel(c, x + cx, y + cy, color);
                gfx_pixel(c, x + w - 1 - cx, y + cy, color);
                gfx_pixel(c, x + cx, y + h - 1 - cy, color);
                gfx_pixel(c, x + w - 1 - cx, y + h - 1 - cy, color);
            }
        }
    }
}

void gfx_line(TriadaCanvas* c, int x0, int y0, int x1, int y1, uint16_t color) {
    int dx = x1 - x0;
    int dy = y1 - y0;
    int sx = dx < 0 ? -1 : 1;
    int sy = dy < 0 ? -1 : 1;
    if(dx < 0) dx = -dx;
    if(dy < 0) dy = -dy;
    int err = dx - dy;
    for(;;) {
        gfx_pixel(c, x0, y0, color);
        if(x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if(e2 > -dy) {
            err -= dy;
            x0 += sx;
        }
        if(e2 < dx) {
            err += dx;
            y0 += sy;
        }
    }
}

void gfx_fill_triangle(TriadaCanvas* c, int x0, int y0, int x1, int y1, int x2, int y2, uint16_t color) {
    /* Scanline fill, vertices sorted by y. */
    int xs[3] = {x0, x1, x2};
    int ys[3] = {y0, y1, y2};
    /* sort by y (3 elements) */
    for(int i = 0; i < 2; i++) {
        for(int j = 0; j < 2 - i; j++) {
            if(ys[j] > ys[j + 1]) {
                int t = ys[j];
                ys[j] = ys[j + 1];
                ys[j + 1] = t;
                t = xs[j];
                xs[j] = xs[j + 1];
                xs[j + 1] = t;
            }
        }
    }
    if(ys[0] == ys[2]) return;
    for(int y = ys[0]; y <= ys[2]; y++) {
        /* edges (x0,y0)-(x2,y2) and the other two */
        int xa = xs[0] + (int)((long)(xs[2] - xs[0]) * (y - ys[0]) / (ys[2] - ys[0]));
        int xb;
        if(y < ys[1]) {
            if(ys[1] == ys[0]) continue;
            xb = xs[0] + (int)((long)(xs[1] - xs[0]) * (y - ys[0]) / (ys[1] - ys[0]));
        } else {
            if(ys[2] == ys[1]) continue;
            xb = xs[1] + (int)((long)(xs[2] - xs[1]) * (y - ys[1]) / (ys[2] - ys[1]));
        }
        if(xa > xb) {
            int t = xa;
            xa = xb;
            xb = t;
        }
        gfx_fill_rect(c, xa, y, xb - xa + 1, 1, color);
    }
}

static void gfx_draw_glyph(TriadaCanvas* c, int x, int y, const TriadaGfxFont* f, uint8_t ch, uint16_t color) {
    if(ch < f->first || ch > f->last) ch = '?';
    int gi = (int)(ch - f->first);
    int rows_bytes = (f->width + 7) / 8;
    const uint8_t* glyph = &f->data[(size_t)gi * f->height * rows_bytes];
    for(int row = 0; row < f->height; row++) {
        int yy = y + row;
        if(yy < 0 || yy >= c->h) continue;
        const uint8_t* g_row = &glyph[row * rows_bytes];
        for(int col = 0; col < f->width; col++) {
            if(g_row[col >> 3] & (0x80u >> (col & 7))) {
                int xx = x + col;
                if(xx >= 0 && xx < c->w) c->fb[yy * c->w + xx] = color;
            }
        }
    }
}

void gfx_text(TriadaCanvas* c, int x, int y, const char* text, TriadaFontId font, uint16_t color) {
    if(!c || !c->fb || !text) return;
    const TriadaGfxFont* f = gfx_get_font(font);
    int px = x;
    for(const char* p = text; *p; p++) {
        if(*p != ' ') gfx_draw_glyph(c, px, y, f, (uint8_t)*p, color);
        px += f->advance;
    }
}

void gfx_text_clip(
    TriadaCanvas* c,
    int x,
    int y,
    int max_w,
    const char* text,
    TriadaFontId font,
    uint16_t color) {
    if(!c || !c->fb || !text || max_w <= 0) return;
    const TriadaGfxFont* f = gfx_get_font(font);
    if(!f->advance) return;
    int max_chars = max_w / f->advance;
    if(max_chars <= 0) return;
    int len = (int)strlen(text);
    char buf[96];
    if(len <= max_chars) {
        gfx_text(c, x, y, text, font, color);
        return;
    }
    int copy = max_chars;
    if(copy > (int)sizeof(buf) - 1) copy = (int)sizeof(buf) - 1;
    if(copy >= 3) {
        memcpy(buf, text, (size_t)(copy - 2));
        buf[copy - 2] = '.';
        buf[copy - 1] = '.';
        buf[copy] = '\0';
        gfx_text(c, x, y, buf, font, color);
    } else {
        memcpy(buf, text, (size_t)copy);
        buf[copy] = '\0';
        gfx_text(c, x, y, buf, font, color);
    }
}

int gfx_text_width(const char* text, TriadaFontId font) {
    if(!text) return 0;
    const TriadaGfxFont* f = gfx_get_font(font);
    return (int)strlen(text) * f->advance;
}

int gfx_font_height(TriadaFontId font) {
    return gfx_get_font(font)->height;
}

int gfx_font_ascent(TriadaFontId font) {
    return gfx_get_font(font)->ascent;
}

int gfx_font_advance(TriadaFontId font) {
    return gfx_get_font(font)->advance;
}

uint16_t gfx_mix(uint16_t a, uint16_t b, uint8_t t) {
    int ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
    int br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
    int r = ar + ((br - ar) * t) / 255;
    int g = ag + ((bg - ag) * t) / 255;
    int bl = ab + ((bb - ab) * t) / 255;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}
