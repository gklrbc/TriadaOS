/* Application registry + generic placeholder pages.
 *
 * Real application screens (Sub-GHz, nRF24, WiFi, BLE, IR, Files) plug in here
 * by returning their TriadaScreen* from triada_ui_app_screen(); until then a
 * generic page renders the app title and its short description. */
#include "triada_ui_internal.h"

#include <stdio.h>
#include <string.h>

static const char* const k_app_title[TRIADA_APP_COUNT] = {
    "Sub-GHz",
    "2.4 GHz",
    "WiFi",
    "BLE",
    "Infrared",
    "Files",
    "System",
    "Self-test",
};

static const char* const k_app_desc[TRIADA_APP_COUNT] = {
    "CC1101 spectrum, read, replay\nFlipper .sub files\n315 / 433.92 / 868.3 / 915 MHz",
    "nRF24 spectrum, jammer, BLE spam\nBT Classic, BLE, Mouse, WiFi, Full\nFixed channel",
    "SNTP time sync (wifi.txt on SD)\nnetwork scan\ndeauthentication",
    "BLE device scan\nBLE spam (Apple, Google,\nSamsung, Microsoft, random)",
    "Remote learn / save / send\nFlipper .ir library on SD\nIR jammer",
    "Simple SD card browser\nFlipper-compatible folders\n/ext/subghz, /ext/infrared",
    "Battery, screen timeouts,\nstorage, memory, version,\nfactory reset",
    "Buttons, IR loop, CC1101,\nnRF24, SD card, battery",
};

const char* triada_ui_app_title(TriadaAppId app) {
    if(app < 0 || app >= TRIADA_APP_COUNT) return "?";
    return k_app_title[app];
}

const char* triada_ui_app_desc(TriadaAppId app) {
    if(app < 0 || app >= TRIADA_APP_COUNT) return "";
    return k_app_desc[app];
}

/* ---- generic placeholder page ---- */

static void page_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    TriadaAppId app = (TriadaAppId)(int)(intptr_t)scr->state;
    const int x = 12, y = r.y + 10, w = TRIADA_SCREEN_W - 24, h = r.h - 20;
    gfx_fill_round_rect(c, x, y, w, h, 10, th->surface);
    gfx_round_frame(c, x, y, w, h, 10, th->border);
    gfx_text(c, x + 12, y + 10, triada_ui_app_title(app), th->font_title, th->text);
    gfx_hline(c, x + 12, y + 35, w - 24, th->border);

    const char* d = triada_ui_app_desc(app);
    const char* line = d;
    int ty = y + 42;
    while(line && *line && ty <= y + h - 16) {
        const char* nl = strchr(line, '\n');
        char buf[64];
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        if(len >= sizeof(buf)) len = sizeof(buf) - 1;
        memcpy(buf, line, len);
        buf[len] = '\0';
        gfx_text(c, x + 12, ty, buf, th->font_text, th->dim);
        ty += 16;
        line = nl ? nl + 1 : NULL;
    }
}

static const TriadaScreenOps k_page_ops = {
    .name = "app-page",
    .draw = page_draw,
};

static TriadaScreen k_pages[TRIADA_APP_COUNT];
static bool k_pages_ready = false;

static void pages_init(void) {
    if(k_pages_ready) return;
    for(int i = 0; i < TRIADA_APP_COUNT; i++) {
        k_pages[i].ops = &k_page_ops;
        k_pages[i].title = k_app_title[i];
        k_pages[i].hints = "hold UP back";
        k_pages[i].state = (void*)(intptr_t)i;
    }
    k_pages_ready = true;
}

TriadaScreen* scr_page_get(TriadaAppId app) {
    pages_init();
    if(app < 0 || app >= TRIADA_APP_COUNT) app = 0;
    return &k_pages[app];
}

static TriadaScreen* (*s_factories[TRIADA_APP_COUNT])(void);

void triada_ui_register_app(TriadaAppId app, TriadaScreen* (*factory)(void)) {
    if(app < 0 || app >= TRIADA_APP_COUNT) return;
    s_factories[app] = factory;
}

TriadaScreen* triada_ui_app_screen(TriadaAppId app) {
    if(app < 0 || app >= TRIADA_APP_COUNT) return scr_page_get(app);
    if(s_factories[app]) return s_factories[app]();
    switch(app) {
    case TRIADA_APP_SYSTEM:
        return scr_system_get();
    case TRIADA_APP_SELFTEST:
        return scr_selftest_get();
    default:
        return scr_page_get(app);
    }
}
