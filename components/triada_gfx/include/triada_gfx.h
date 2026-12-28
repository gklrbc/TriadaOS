#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TRIADA_SCREEN_W 320
#define TRIADA_SCREEN_H 170

/* RGB565 colour helper (native, little-endian). */
#define TRIADA_RGB565(r, g, b) \
    ((uint16_t)((((uint16_t)(r) & 0xF8u) << 8) | (((uint16_t)(g) & 0xFCu) << 3) | ((uint16_t)(b) >> 3)))

/* Dark minimal palette with a blue accent. */
#define TRIADA_COLOR_BG        TRIADA_RGB565(10, 14, 20)
#define TRIADA_COLOR_SURFACE   TRIADA_RGB565(17, 23, 33)
#define TRIADA_COLOR_SURFACE2  TRIADA_RGB565(24, 33, 46)
#define TRIADA_COLOR_BORDER    TRIADA_RGB565(38, 50, 66)
#define TRIADA_COLOR_TEXT      TRIADA_RGB565(230, 237, 243)
#define TRIADA_COLOR_DIM       TRIADA_RGB565(139, 152, 165)
#define TRIADA_COLOR_MUTED     TRIADA_RGB565(91, 103, 115)
#define TRIADA_COLOR_ACCENT    TRIADA_RGB565(59, 130, 246)
#define TRIADA_COLOR_ACCENT_HI TRIADA_RGB565(96, 165, 250)
#define TRIADA_COLOR_ACCENT_LO TRIADA_RGB565(28, 58, 102)
#define TRIADA_COLOR_CYAN      TRIADA_RGB565(56, 189, 248)
#define TRIADA_COLOR_GREEN     TRIADA_RGB565(52, 211, 153)
#define TRIADA_COLOR_YELLOW    TRIADA_RGB565(251, 191, 36)
#define TRIADA_COLOR_RED       TRIADA_RGB565(248, 113, 113)

/* 1bpp monospace bitmap font. Glyph bitmaps are row-major, MSB = leftmost pixel,
 * each glyph is height * ((width + 7) / 8) bytes. */
typedef struct {
    uint8_t width;
    uint8_t height;
    uint8_t advance;
    uint8_t ascent;
    uint8_t first;
    uint8_t last;
    const uint8_t* data;
} TriadaGfxFont;

extern const TriadaGfxFont triada_gfx_font_small;
extern const TriadaGfxFont triada_gfx_font_medium;
extern const TriadaGfxFont triada_gfx_font_big;

typedef enum {
    TRIADA_FONT_SMALL = 0, /* 14 px Consolas */
    TRIADA_FONT_MEDIUM,    /* 20 px Consolas Bold */
    TRIADA_FONT_BIG,       /* 44 px Consolas Bold */
} TriadaFontId;

typedef struct {
    uint16_t* fb;
    int w;
    int h;
} TriadaCanvas;

void gfx_init(TriadaCanvas* c, uint16_t* fb, int w, int h);
void gfx_clear(TriadaCanvas* c, uint16_t color);

void gfx_pixel(TriadaCanvas* c, int x, int y, uint16_t color);
void gfx_fill_rect(TriadaCanvas* c, int x, int y, int w, int h, uint16_t color);
void gfx_frame(TriadaCanvas* c, int x, int y, int w, int h, uint16_t color);
void gfx_fill_round_rect(TriadaCanvas* c, int x, int y, int w, int h, int r, uint16_t color);
void gfx_round_frame(TriadaCanvas* c, int x, int y, int w, int h, int r, uint16_t color);
void gfx_hline(TriadaCanvas* c, int x, int y, int w, uint16_t color);
void gfx_vline(TriadaCanvas* c, int x, int y, int h, uint16_t color);
void gfx_line(TriadaCanvas* c, int x0, int y0, int x1, int y1, uint16_t color);
void gfx_fill_triangle(TriadaCanvas* c, int x0, int y0, int x1, int y1, int x2, int y2, uint16_t color);

/* Text: (x, y) is the top-left corner of the line box (ascender top). */
void gfx_text(TriadaCanvas* c, int x, int y, const char* text, TriadaFontId font, uint16_t color);
void gfx_text_clip(TriadaCanvas* c, int x, int y, int max_w, const char* text, TriadaFontId font, uint16_t color);
int gfx_text_width(const char* text, TriadaFontId font);
int gfx_font_height(TriadaFontId font);
int gfx_font_ascent(TriadaFontId font);
int gfx_font_advance(TriadaFontId font);

/* Linear colour interpolation, t = 0 -> a, 255 -> b. */
uint16_t gfx_mix(uint16_t a, uint16_t b, uint8_t t);

#ifdef __cplusplus
}
#endif
