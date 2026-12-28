#pragma once

/* TriadaOS UI — internal framework header shared by the core, the widgets and
 * the screen implementations.  Screens are pluggable: each screen only
 * implements TriadaScreenOps and is pushed on the UI stack.  Adding or
 * replacing a screen does not touch the core. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "triada_gfx.h"
#include "triada_ui.h"
#include "triada_ui_theme.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TRIADA_UI_MAX_STACK 8

typedef struct TriadaUi TriadaUi;
typedef struct TriadaScreen TriadaScreen;

typedef struct {
    int x, y, w, h;
} TriadaRect;

typedef struct {
    const char* name;
    /* Called when the screen becomes active. Optional. */
    void (*enter)(TriadaScreen* scr, TriadaUi* ui);
    /* Called when the screen is popped. Optional. */
    void (*exit)(TriadaScreen* scr, TriadaUi* ui);
    /* Return true if the key was consumed. If BACK is not consumed the core
     * pops the screen (when there is a screen below it). Optional. */
    bool (*input)(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev);
    /* Draw the screen content (chrome — status bar and footer — is drawn by
     * the core around this). Optional. */
    void (*draw)(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c);
    /* Optional per-frame tick for animations. Return true to request redraw. */
    bool (*tick)(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms);
} TriadaScreenOps;

struct TriadaScreen {
    const TriadaScreenOps* ops;
    const char* title; /* status bar title (NULL = no title) */
    const char* hints; /* footer hint text (NULL = no hints) */
    void* state; /* optional private persistent state */
};

struct TriadaUi {
    TriadaUiPlatform p;
    const TriadaTheme* th;
    TriadaSettings settings;

    uint16_t* fb_disp;
    uint16_t* fb_new;
    TriadaCanvas c_disp;
    TriadaCanvas c_new;

    TriadaScreen* stack[TRIADA_UI_MAX_STACK];
    int depth;

    /* screen transition wipe */
    bool anim_active;
    int anim_dir;
    uint32_t anim_start;
    int anim_edge;

    /* toast */
    bool toast_active;
    char toast[64];
    uint32_t toast_until;

    /* modal confirm dialog */
    bool confirm_active;
    char confirm_title[48];
    char confirm_body[80];
    char confirm_yes[24];
    void (*confirm_cb)(TriadaUi* ui, void* ctx);
    void* confirm_ctx;

    /* render bookkeeping */
    bool dirty;
    int last_min;
};

/* ---- core services available to screens ---- */
void ui_push(TriadaUi* ui, TriadaScreen* scr, int dir); /* dir > 0 forward, < 0 back, 0 instant */
void ui_pop(TriadaUi* ui);
void ui_confirm(
    TriadaUi* ui,
    const char* title,
    const char* body,
    const char* yes_label,
    void (*cb)(TriadaUi* ui, void* ctx),
    void* ctx);
void ui_draw_statusbar(TriadaUi* ui, TriadaCanvas* c, const char* title);
void ui_draw_footer(TriadaUi* ui, TriadaCanvas* c, const char* hints);
TriadaRect ui_content_rect(const TriadaUi* ui);
uint32_t ui_millis(TriadaUi* ui);
void ui_get_battery(TriadaUi* ui, int* pct, float* volts, bool* charging);
uint16_t ui_battery_color(const TriadaTheme* th, int pct);

/* ---- reusable list widget ---- */
typedef struct {
    int sel;
    int top;
    int count;
    int rows;
} TriadaList;

void ui_list_init(TriadaList* l, int count, int rows);
bool ui_list_move(TriadaList* l, int delta, bool wrap);
void ui_list_fix(TriadaList* l);

/* row callback: fill label/value (value may be empty) and optional value colour */
typedef void (*TriadaListRowFn)(
    void* ctx,
    int index,
    bool selected,
    char* label,
    size_t label_cap,
    char* value,
    size_t value_cap,
    uint16_t* value_color);

void ui_list_draw(
    TriadaCanvas* c,
    const TriadaTheme* th,
    TriadaRect area,
    const TriadaList* l,
    TriadaListRowFn row_fn,
    void* ctx);

/* ---- shared artwork (triada_ui_art.c) ---- */
/* Triada emblem: orbiting arc segments around a T monogram. radius is the
 * outer ring radius in pixels (24.5 matches the desktop logo). */
void ui_draw_emblem(TriadaCanvas* c, const TriadaTheme* th, int cx, int cy, float rot, float radius);

/* ---- on-screen keyboard / text prompt ---- */
typedef void (*UiTextDoneFn)(TriadaUi* ui, const char* text, void* ctx);
/* Pushes the keyboard screen with the given title, initial text, optional
 * password masking and max length. on_done runs with the final text (the
 * screen has already been popped), so it may push the next screen. */
void ui_text_input(
    TriadaUi* ui,
    const char* title,
    const char* initial,
    bool password,
    size_t max_len,
    UiTextDoneFn on_done,
    void* ctx);

/* ---- screens ---- */
TriadaScreen* scr_desktop_get(void);
TriadaScreen* scr_menu_get(void);
TriadaScreen* scr_system_get(void);
TriadaScreen* scr_selftest_get(void);
TriadaScreen* scr_page_get(TriadaAppId app); /* generic page for placeholder apps */
TriadaScreen* scr_keyboard_get(void);

const char* triada_ui_app_title(TriadaAppId app);
const char* triada_ui_app_desc(TriadaAppId app);
TriadaScreen* triada_ui_app_screen(TriadaAppId app); /* app registry */

/* Register a real screen factory for an app (overrides the built-in
 * placeholder; System and Self-test stay built in). Called by triada_apps. */
void triada_ui_register_app(TriadaAppId app, TriadaScreen* (*factory)(void));

#ifdef __cplusplus
}
#endif
