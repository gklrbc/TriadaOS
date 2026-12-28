#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "triada_gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A theme is pure data: colours + layout metrics + font roles.  Swapping the UI
 * look means swapping this struct (or adding another const TriadaTheme); no
 * screen code needs to change. */
typedef struct {
    const char* name;

    /* palette */
    uint16_t bg;
    uint16_t surface;
    uint16_t surface2;
    uint16_t border;
    uint16_t text;
    uint16_t dim;
    uint16_t muted;
    uint16_t accent;
    uint16_t accent_hi;
    uint16_t accent_lo;
    uint16_t green;
    uint16_t yellow;
    uint16_t red;

    /* layout metrics (pixels) */
    uint8_t status_h; /* status bar height (0 = hidden) */
    uint8_t footer_h; /* footer hint bar height (0 = hidden) */
    uint8_t row_h; /* list row height */
    uint8_t radius; /* card corner radius */
    uint8_t radius_row; /* list selection radius */
    uint8_t pad; /* generic inner padding */

    /* font roles */
    TriadaFontId font_text;
    TriadaFontId font_title;
    TriadaFontId font_clock;

    bool show_hints; /* draw footer hint text */
    bool show_statusbar;
} TriadaTheme;

extern const TriadaTheme triada_theme_dark_blue;
extern const TriadaTheme triada_theme_neon_purple;
extern const TriadaTheme triada_theme_matrix;
extern const TriadaTheme triada_theme_sunset;
extern const TriadaTheme triada_theme_ice;
extern const TriadaTheme triada_theme_crimson;

/* Built-in theme packs. by_name returns the default (dark-blue) for NULL or an
 * unknown name. list returns the array of pointers to all themes in menu order
 * (count receives the number of entries). */
const TriadaTheme* triada_theme_by_name(const char* name);
const TriadaTheme* const* triada_theme_list(size_t* count);

#ifdef __cplusplus
}
#endif
