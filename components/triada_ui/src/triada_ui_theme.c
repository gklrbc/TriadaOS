#include "triada_ui_theme.h"

#include <string.h>

/* Layout metrics shared by every built-in pack (colours are what changes;
 * matrix also squares off the corners for a CRT flavour). */
#define THEME_METRICS                                                                        \
    .status_h = 18, .footer_h = 19, .row_h = 16, .radius = 8, .radius_row = 4, .pad = 6,     \
    .font_text = TRIADA_FONT_SMALL, .font_title = TRIADA_FONT_MEDIUM,                        \
    .font_clock = TRIADA_FONT_BIG, .show_hints = true, .show_statusbar = true

/* Default TriadaOS theme: dark minimal with a blue accent. */
const TriadaTheme triada_theme_dark_blue = {
    .name = "dark-blue",
    .bg = TRIADA_RGB565(10, 14, 20),
    .surface = TRIADA_RGB565(17, 23, 33),
    .surface2 = TRIADA_RGB565(24, 33, 46),
    .border = TRIADA_RGB565(38, 50, 66),
    .text = TRIADA_RGB565(230, 237, 243),
    .dim = TRIADA_RGB565(139, 152, 165),
    .muted = TRIADA_RGB565(91, 103, 115),
    .accent = TRIADA_RGB565(59, 130, 246),
    .accent_hi = TRIADA_RGB565(96, 165, 250),
    .accent_lo = TRIADA_RGB565(28, 58, 102),
    .green = TRIADA_RGB565(52, 211, 153),
    .yellow = TRIADA_RGB565(251, 191, 36),
    .red = TRIADA_RGB565(248, 113, 113),
    THEME_METRICS,
};

/* Violet night: deep purple surfaces with a neon violet accent. */
const TriadaTheme triada_theme_neon_purple = {
    .name = "neon-purple",
    .bg = TRIADA_RGB565(14, 10, 22),
    .surface = TRIADA_RGB565(24, 17, 38),
    .surface2 = TRIADA_RGB565(34, 24, 54),
    .border = TRIADA_RGB565(58, 42, 86),
    .text = TRIADA_RGB565(240, 232, 255),
    .dim = TRIADA_RGB565(170, 150, 200),
    .muted = TRIADA_RGB565(110, 92, 140),
    .accent = TRIADA_RGB565(147, 51, 234),
    .accent_hi = TRIADA_RGB565(192, 132, 252),
    .accent_lo = TRIADA_RGB565(88, 28, 135),
    .green = TRIADA_RGB565(74, 222, 128),
    .yellow = TRIADA_RGB565(253, 200, 68),
    .red = TRIADA_RGB565(251, 113, 133),
    THEME_METRICS,
};

/* Matrix: green phosphor on near-black, sharp corners. */
const TriadaTheme triada_theme_matrix = {
    .name = "matrix",
    .bg = TRIADA_RGB565(4, 12, 8),
    .surface = TRIADA_RGB565(10, 22, 15),
    .surface2 = TRIADA_RGB565(14, 32, 22),
    .border = TRIADA_RGB565(26, 58, 40),
    .text = TRIADA_RGB565(220, 245, 225),
    .dim = TRIADA_RGB565(130, 168, 140),
    .muted = TRIADA_RGB565(80, 110, 90),
    .accent = TRIADA_RGB565(22, 163, 74),
    .accent_hi = TRIADA_RGB565(74, 222, 128),
    .accent_lo = TRIADA_RGB565(20, 83, 45),
    .green = TRIADA_RGB565(74, 222, 128),
    .yellow = TRIADA_RGB565(250, 204, 21),
    .red = TRIADA_RGB565(248, 113, 113),
    .status_h = 18,
    .footer_h = 19,
    .row_h = 16,
    .radius = 2,
    .radius_row = 1,
    .pad = 6,
    .font_text = TRIADA_FONT_SMALL,
    .font_title = TRIADA_FONT_MEDIUM,
    .font_clock = TRIADA_FONT_BIG,
    .show_hints = true,
    .show_statusbar = true,
};

/* Sunset: warm espresso surfaces with a burnt-orange accent. */
const TriadaTheme triada_theme_sunset = {
    .name = "sunset",
    .bg = TRIADA_RGB565(16, 10, 8),
    .surface = TRIADA_RGB565(28, 18, 14),
    .surface2 = TRIADA_RGB565(40, 26, 18),
    .border = TRIADA_RGB565(66, 44, 30),
    .text = TRIADA_RGB565(250, 240, 230),
    .dim = TRIADA_RGB565(176, 150, 130),
    .muted = TRIADA_RGB565(115, 96, 82),
    .accent = TRIADA_RGB565(194, 65, 12),
    .accent_hi = TRIADA_RGB565(251, 146, 60),
    .accent_lo = TRIADA_RGB565(124, 45, 18),
    .green = TRIADA_RGB565(52, 211, 153),
    .yellow = TRIADA_RGB565(253, 224, 71),
    .red = TRIADA_RGB565(248, 113, 113),
    THEME_METRICS,
};

/* Ice: cold navy surfaces with a sky-cyan accent. */
const TriadaTheme triada_theme_ice = {
    .name = "ice",
    .bg = TRIADA_RGB565(6, 14, 20),
    .surface = TRIADA_RGB565(12, 24, 34),
    .surface2 = TRIADA_RGB565(18, 35, 48),
    .border = TRIADA_RGB565(32, 56, 74),
    .text = TRIADA_RGB565(225, 242, 250),
    .dim = TRIADA_RGB565(138, 165, 180),
    .muted = TRIADA_RGB565(88, 112, 128),
    .accent = TRIADA_RGB565(2, 132, 199),
    .accent_hi = TRIADA_RGB565(56, 189, 248),
    .accent_lo = TRIADA_RGB565(7, 89, 133),
    .green = TRIADA_RGB565(45, 212, 191),
    .yellow = TRIADA_RGB565(250, 204, 21),
    .red = TRIADA_RGB565(251, 113, 133),
    THEME_METRICS,
};

/* Crimson: dark wine surfaces with a red accent. */
const TriadaTheme triada_theme_crimson = {
    .name = "crimson",
    .bg = TRIADA_RGB565(16, 8, 10),
    .surface = TRIADA_RGB565(26, 14, 18),
    .surface2 = TRIADA_RGB565(38, 20, 26),
    .border = TRIADA_RGB565(64, 34, 42),
    .text = TRIADA_RGB565(250, 235, 238),
    .dim = TRIADA_RGB565(178, 145, 152),
    .muted = TRIADA_RGB565(115, 88, 96),
    .accent = TRIADA_RGB565(220, 38, 38),
    .accent_hi = TRIADA_RGB565(248, 113, 113),
    .accent_lo = TRIADA_RGB565(127, 29, 29),
    .green = TRIADA_RGB565(74, 222, 128),
    .yellow = TRIADA_RGB565(251, 191, 36),
    .red = TRIADA_RGB565(248, 113, 113),
    THEME_METRICS,
};

static const TriadaTheme* const k_themes[] = {
    &triada_theme_dark_blue,
    &triada_theme_neon_purple,
    &triada_theme_matrix,
    &triada_theme_sunset,
    &triada_theme_ice,
    &triada_theme_crimson,
};

const TriadaTheme* const* triada_theme_list(size_t* count) {
    if(count) *count = sizeof(k_themes) / sizeof(k_themes[0]);
    return k_themes;
}

const TriadaTheme* triada_theme_by_name(const char* name) {
    if(!name || !name[0]) return &triada_theme_dark_blue;
    size_t n = sizeof(k_themes) / sizeof(k_themes[0]);
    for(size_t i = 0; i < n; i++) {
        if(strcmp(k_themes[i]->name, name) == 0) return k_themes[i];
    }
    return &triada_theme_dark_blue;
}
