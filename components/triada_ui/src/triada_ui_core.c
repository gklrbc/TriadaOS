#include "triada_ui_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UI_W TRIADA_SCREEN_W
#define UI_H TRIADA_SCREEN_H

#define TRANSITION_MS 170u

static uint32_t core_now(TriadaUi* ui) {
    return ui->p.millis ? ui->p.millis(ui->p.ctx) : 0;
}

uint32_t ui_millis(TriadaUi* ui) {
    return core_now(ui);
}

static int clamp_i(int v, int lo, int hi) {
    if(v < lo) return lo;
    if(v > hi) return hi;
    return v;
}

const char* triada_ui_log_level_name(uint8_t level) {
    switch(level) {
    case 0:
        return "off";
    case 1:
        return "error";
    case 2:
        return "warn";
    case 4:
        return "debug";
    default:
        return "info";
    }
}

uint16_t ui_battery_color(const TriadaTheme* th, int pct) {
    if(pct > 50) return th->green;
    if(pct > 20) return th->yellow;
    return th->red;
}

void ui_get_battery(TriadaUi* ui, int* pct, float* volts, bool* charging) {
    *pct = -1;
    *volts = 0.0f;
    *charging = false;
    if(ui->p.get_battery) ui->p.get_battery(ui->p.ctx, pct, volts, charging);
}

TriadaRect ui_content_rect(const TriadaUi* ui) {
    const TriadaTheme* th = ui->th;
    int top = th->show_statusbar ? th->status_h : 0;
    int bottom = th->footer_h;
    TriadaRect r;
    r.x = 0;
    r.y = top;
    r.w = UI_W;
    r.h = UI_H - top - bottom;
    return r;
}

/* ------------------------------------------------------------------------- */
/* Chrome: status bar + footer hints                                         */
/* ------------------------------------------------------------------------- */

void ui_draw_statusbar(TriadaUi* ui, TriadaCanvas* c, const char* title) {
    const TriadaTheme* th = ui->th;
    int sh = th->status_h;
    if(sh <= 0) return;
    gfx_fill_rect(c, 0, 0, UI_W, sh, th->surface);
    gfx_hline(c, 0, sh - 1, UI_W, th->border);

    if(title) {
        gfx_text(c, 6, 1, title, th->font_text, th->accent_hi);
        if(strcmp(title, "TriadaOS") == 0 && ui->p.get_version) {
            const char* ver = ui->p.get_version(ui->p.ctx);
            if(ver && ver[0]) {
                gfx_text(
                    c,
                    6 + gfx_text_width(title, th->font_text) + 8,
                    1,
                    ver,
                    th->font_text,
                    th->muted);
            }
        }
    }

    int pct = -1;
    float volts = 0.0f;
    bool charging = false;
    ui_get_battery(ui, &pct, &volts, &charging);

    TriadaDateTime dt;
    memset(&dt, 0, sizeof(dt));
    if(ui->p.get_datetime) ui->p.get_datetime(ui->p.ctx, &dt);

    TriadaSdInfo sd;
    memset(&sd, 0, sizeof(sd));
    if(ui->p.get_sd_info) ui->p.get_sd_info(ui->p.ctx, &sd);

    char buf[48];
    int x = UI_W - 6;

    if(dt.valid) {
        snprintf(buf, sizeof(buf), "%02d:%02d", dt.hour, dt.min);
        int w = gfx_text_width(buf, th->font_text);
        x -= w;
        gfx_text(c, x, 1, buf, th->font_text, th->text);
        x -= 8;
    }

    if(pct >= 0) {
        snprintf(buf, sizeof(buf), "%d%%", pct);
        int w = gfx_text_width(buf, th->font_text);
        x -= w;
        uint16_t col = ui_battery_color(th, pct);
        gfx_text(c, x, 1, buf, th->font_text, col);
        int bx = x - 23;
        gfx_round_frame(c, bx, 5, 16, 9, 2, th->dim);
        gfx_fill_rect(c, bx + 16, 7, 2, 5, th->dim);
        int fill = (clamp_i(pct, 0, 100) * 12) / 100;
        if(fill > 0) gfx_fill_rect(c, bx + 2, 7, fill, 5, col);
        x = bx - 8;
    }

    const char* sd_txt = "SD";
    int sdw = gfx_text_width(sd_txt, th->font_text);
    gfx_text(c, x - sdw, 1, sd_txt, th->font_text, sd.present ? th->dim : th->muted);
}

void ui_draw_footer(TriadaUi* ui, TriadaCanvas* c, const char* hints) {
    const TriadaTheme* th = ui->th;
    if(th->footer_h <= 0) return;
    int y = UI_H - th->footer_h;
    gfx_hline(c, 0, y, UI_W, th->border);
    if(!th->show_hints || !hints || !hints[0]) return;
    int w = gfx_text_width(hints, th->font_text);
    gfx_text(c, (UI_W - w) / 2, y + 3, hints, th->font_text, th->dim);
}

/* ------------------------------------------------------------------------- */
/* Screen rendering + transitions                                            */
/* ------------------------------------------------------------------------- */

static TriadaScreen* top_screen(TriadaUi* ui) {
    return ui->depth > 0 ? ui->stack[ui->depth - 1] : NULL;
}

static void render_current(TriadaUi* ui, TriadaCanvas* c) {
    const TriadaTheme* th = ui->th;
    gfx_clear(c, th->bg);
    TriadaScreen* scr = top_screen(ui);
    if(!scr) return;
    if(th->show_statusbar && scr->title) ui_draw_statusbar(ui, c, scr->title);
    if(scr->ops && scr->ops->draw) scr->ops->draw(scr, ui, c);
    if(th->show_hints && scr->hints) ui_draw_footer(ui, c, scr->hints);
}

static void copy_columns(uint16_t* dst, const uint16_t* src, int x0, int x1) {
    if(x1 <= x0) return;
    size_t bytes = (size_t)(x1 - x0) * sizeof(uint16_t);
    for(int y = 0; y < UI_H; y++) {
        memcpy(&dst[(size_t)y * UI_W + x0], &src[(size_t)y * UI_W + x0], bytes);
    }
}

static void begin_transition(TriadaUi* ui, int dir) {
    render_current(ui, &ui->c_new);
    if(dir == 0) {
        memcpy(ui->fb_disp, ui->fb_new, (size_t)UI_W * UI_H * sizeof(uint16_t));
        ui->anim_active = false;
        return;
    }
    ui->anim_active = true;
    ui->anim_dir = dir;
    ui->anim_start = core_now(ui);
    ui->anim_edge = dir > 0 ? UI_W : 0;
    ui->dirty = true;
}

void ui_push(TriadaUi* ui, TriadaScreen* scr, int dir) {
    if(!ui || !scr || ui->depth >= TRIADA_UI_MAX_STACK) return;
    ui->stack[ui->depth++] = scr;
    if(scr->ops && scr->ops->enter) scr->ops->enter(scr, ui);
    begin_transition(ui, dir);
}

void ui_pop(TriadaUi* ui) {
    if(!ui || ui->depth <= 1) return;
    TriadaScreen* scr = top_screen(ui);
    if(scr && scr->ops && scr->ops->exit) scr->ops->exit(scr, ui);
    ui->depth--;
    begin_transition(ui, -1);
}

void ui_confirm(
    TriadaUi* ui,
    const char* title,
    const char* body,
    const char* yes_label,
    void (*cb)(TriadaUi* ui, void* ctx),
    void* ctx) {
    if(!ui) return;
    snprintf(ui->confirm_title, sizeof(ui->confirm_title), "%s", title ? title : "");
    snprintf(ui->confirm_body, sizeof(ui->confirm_body), "%s", body ? body : "");
    snprintf(
        ui->confirm_yes,
        sizeof(ui->confirm_yes),
        "SEL %s",
        (yes_label && yes_label[0]) ? yes_label : "confirm");
    ui->confirm_cb = cb;
    ui->confirm_ctx = ctx;
    ui->confirm_active = true;
    ui->dirty = true;
}

/* ------------------------------------------------------------------------- */
/* Lifecycle                                                                 */
/* ------------------------------------------------------------------------- */

TriadaUi* triada_ui_create(const TriadaUiPlatform* platform, const TriadaSettings* initial) {
    if(!platform) return NULL;
    TriadaUi* ui = (TriadaUi*)calloc(1, sizeof(TriadaUi));
    if(!ui) return NULL;
    ui->p = *platform;
    if(initial) ui->settings = *initial;
    if(ui->settings.brightness < 20 || ui->settings.brightness > 100) ui->settings.brightness = 80;
    if(ui->settings.dim_sec < 10) ui->settings.dim_sec = 180;
    if(ui->settings.sleep_sec < 30) ui->settings.sleep_sec = 300;
    if(ui->settings.list_rows < 4 || ui->settings.list_rows > 8) ui->settings.list_rows = 7;
    if(ui->settings.log_level > 4) ui->settings.log_level = 3;
    ui->th = triada_theme_by_name(ui->settings.theme);
    snprintf(ui->settings.theme, sizeof(ui->settings.theme), "%s", ui->th->name);

    size_t fb_bytes = (size_t)UI_W * UI_H * sizeof(uint16_t);
    ui->fb_disp = ui->p.fb_alloc ? (uint16_t*)ui->p.fb_alloc(ui->p.ctx, fb_bytes) : NULL;
    ui->fb_new = ui->p.fb_alloc ? (uint16_t*)ui->p.fb_alloc(ui->p.ctx, fb_bytes) : NULL;
    if(!ui->fb_disp || !ui->fb_new) {
        if(ui->fb_disp && ui->p.fb_free) ui->p.fb_free(ui->p.ctx, ui->fb_disp);
        if(ui->fb_new && ui->p.fb_free) ui->p.fb_free(ui->p.ctx, ui->fb_new);
        free(ui);
        return NULL;
    }
    gfx_init(&ui->c_disp, ui->fb_disp, UI_W, UI_H);
    gfx_init(&ui->c_new, ui->fb_new, UI_W, UI_H);
    ui->last_min = -1;

    TriadaScreen* desktop = scr_desktop_get();
    ui->stack[ui->depth++] = desktop;
    if(desktop->ops && desktop->ops->enter) desktop->ops->enter(desktop, ui);
    render_current(ui, &ui->c_new);
    memcpy(ui->fb_disp, ui->fb_new, fb_bytes);
    ui->dirty = true;
    return ui;
}

void triada_ui_destroy(TriadaUi* ui) {
    if(!ui) return;
    while(ui->depth > 0) {
        TriadaScreen* scr = ui->stack[--ui->depth];
        if(scr && scr->ops && scr->ops->exit) scr->ops->exit(scr, ui);
    }
    if(ui->fb_disp && ui->p.fb_free) ui->p.fb_free(ui->p.ctx, ui->fb_disp);
    if(ui->fb_new && ui->p.fb_free) ui->p.fb_free(ui->p.ctx, ui->fb_new);
    free(ui);
}

TriadaSettings* triada_ui_settings(TriadaUi* ui) {
    return ui ? &ui->settings : NULL;
}

void triada_ui_set_settings(TriadaUi* ui, const TriadaSettings* s) {
    if(!ui || !s) return;
    ui->settings = *s;
    ui->dirty = true;
}

void triada_ui_toast(TriadaUi* ui, const char* msg) {
    if(!ui || !msg) return;
    strncpy(ui->toast, msg, sizeof(ui->toast) - 1);
    ui->toast[sizeof(ui->toast) - 1] = '\0';
    ui->toast_active = true;
    ui->toast_until = core_now(ui) + 1800u;
    ui->dirty = true;
}

void triada_ui_time_changed(TriadaUi* ui) {
    if(!ui) return;
    ui->last_min = -1;
    ui->dirty = true;
}

void triada_ui_invalidate(TriadaUi* ui) {
    if(ui) ui->dirty = true;
}

const uint16_t* triada_ui_framebuffer(const TriadaUi* ui) {
    return ui ? ui->fb_disp : NULL;
}

void triada_ui_set_theme(TriadaUi* ui, const TriadaTheme* theme) {
    if(!ui || !theme) return;
    ui->th = theme;
    ui->dirty = true;
}

/* ------------------------------------------------------------------------- */
/* Input routing                                                             */
/* ------------------------------------------------------------------------- */

void triada_ui_input(TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    if(!ui || ui->anim_active) return;

    if(ui->confirm_active) {
        if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
            ui->confirm_active = false;
            void (*cb)(TriadaUi*, void*) = ui->confirm_cb;
            void* ctx = ui->confirm_ctx;
            ui->confirm_cb = NULL;
            ui->confirm_ctx = NULL;
            ui->dirty = true;
            if(cb) cb(ui, ctx);
        } else if((key == TRIADA_KEY_UP && ev == TRIADA_KEY_SHORT) || key == TRIADA_KEY_BACK) {
            ui->confirm_active = false;
            ui->confirm_cb = NULL;
            ui->confirm_ctx = NULL;
            ui->dirty = true;
        }
        return;
    }

    TriadaScreen* scr = top_screen(ui);
    if(!scr) return;
    bool handled = false;
    if(scr->ops && scr->ops->input) handled = scr->ops->input(scr, ui, key, ev);
    if(!handled && key == TRIADA_KEY_BACK) {
        if(ui->depth > 1) ui_pop(ui);
    }
}

/* ------------------------------------------------------------------------- */
/* Tick + overlays                                                           */
/* ------------------------------------------------------------------------- */

static void draw_toast(TriadaUi* ui, TriadaCanvas* c) {
    if(!ui->toast_active) return;
    const TriadaTheme* th = ui->th;
    int tw = gfx_text_width(ui->toast, th->font_text);
    int w = tw + 24;
    if(w > UI_W - 16) w = UI_W - 16;
    int x = (UI_W - w) / 2;
    int y = UI_H - th->footer_h - 30;
    gfx_fill_round_rect(c, x, y, w, 22, 6, th->surface2);
    gfx_round_frame(c, x, y, w, 22, 6, th->accent);
    gfx_text_clip(c, x + 12, y + 3, w - 24, ui->toast, th->font_text, th->text);
}

static void draw_confirm(TriadaUi* ui, TriadaCanvas* c) {
    if(!ui->confirm_active) return;
    const TriadaTheme* th = ui->th;
    const int w = 264, h = 82;
    const int x = (UI_W - w) / 2, y = 38;
    gfx_fill_round_rect(c, x, y, w, h, 10, th->surface2);
    gfx_round_frame(c, x, y, w, h, 10, th->accent);
    gfx_text_clip(c, x + 16, y + 10, w - 32, ui->confirm_title, th->font_title, th->text);
    gfx_text_clip(c, x + 16, y + 36, w - 32, ui->confirm_body, th->font_text, th->dim);
    gfx_text(c, x + 16, y + 56, ui->confirm_yes, th->font_text, th->red);
    gfx_text(c, x + 180, y + 56, "UP cancel", th->font_text, th->accent_hi);
}

bool triada_ui_tick(TriadaUi* ui) {
    if(!ui) return false;
    uint32_t now = core_now(ui);
    bool need = ui->dirty;

    if(ui->toast_active && (int32_t)(now - ui->toast_until) >= 0) {
        ui->toast_active = false;
        need = true;
    }

    TriadaDateTime dt;
    memset(&dt, 0, sizeof(dt));
    if(ui->p.get_datetime && ui->p.get_datetime(ui->p.ctx, &dt) && dt.valid) {
        if(dt.min != ui->last_min) {
            ui->last_min = dt.min;
            need = true;
        }
    }

    if(ui->anim_active) need = true;

    TriadaScreen* scr = top_screen(ui);
    if(scr && scr->ops && scr->ops->tick) {
        if(scr->ops->tick(scr, ui, now)) need = true;
    }

    if(!need) return false;
    ui->dirty = false;

    if(ui->confirm_active) {
        /* overlays are painted on top of the cached screen frame */
        memcpy(ui->fb_disp, ui->fb_new, (size_t)UI_W * UI_H * sizeof(uint16_t));
        draw_toast(ui, &ui->c_disp);
        draw_confirm(ui, &ui->c_disp);
        return true;
    }

    size_t fb_bytes = (size_t)UI_W * UI_H * sizeof(uint16_t);

    if(ui->anim_active) {
        uint32_t el = now - ui->anim_start;
        uint32_t p = el >= TRANSITION_MS ? 1000u : (el * 1000u / TRANSITION_MS);
        uint32_t inv = 1000u - p;
        uint32_t e = 1000u - (inv * inv * inv) / 1000000u; /* ease-out cubic */
        if(ui->anim_dir > 0) {
            int edge = UI_W - (int)((UI_W * e) / 1000u);
            copy_columns(ui->fb_disp, ui->fb_new, edge, ui->anim_edge);
            ui->anim_edge = edge;
            if(edge > 1) gfx_vline(&ui->c_disp, edge - 2, 0, UI_H, ui->th->accent_hi);
            if(edge > 0) gfx_vline(&ui->c_disp, edge - 1, 0, UI_H, ui->th->accent);
        } else {
            int edge = (int)((UI_W * e) / 1000u);
            copy_columns(ui->fb_disp, ui->fb_new, ui->anim_edge, edge);
            ui->anim_edge = edge;
            if(edge + 1 < UI_W) gfx_vline(&ui->c_disp, edge + 1, 0, UI_H, ui->th->accent_hi);
            if(edge < UI_W) gfx_vline(&ui->c_disp, edge, 0, UI_H, ui->th->accent);
        }
        if(p >= 1000u) {
            ui->anim_active = false;
            /* A screen tick may have changed state during the slide: render the
             * final frame now so the settled screen never shows stale content. */
            render_current(ui, &ui->c_new);
            memcpy(ui->fb_disp, ui->fb_new, fb_bytes);
            draw_toast(ui, &ui->c_disp);
        }
        return true;
    }

    render_current(ui, &ui->c_new);
    memcpy(ui->fb_disp, ui->fb_new, fb_bytes);
    draw_toast(ui, &ui->c_disp);
    return true;
}
