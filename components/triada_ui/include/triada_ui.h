#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "triada_gfx.h"
#include "triada_ui_theme.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TRIADA_KEY_UP = 0,
    TRIADA_KEY_DOWN,
    TRIADA_KEY_LEFT,
    TRIADA_KEY_RIGHT,
    TRIADA_KEY_OK,
    TRIADA_KEY_BACK,
} TriadaKey;

typedef enum {
    TRIADA_KEY_SHORT = 0,
    TRIADA_KEY_LONG,
    TRIADA_KEY_REPEAT,
} TriadaKeyEvent;

typedef struct {
    uint8_t brightness; /* 20..100 % */
    uint16_t dim_sec; /* backlight dim timeout */
    uint16_t sleep_sec; /* deep sleep timeout */
    uint8_t list_rows; /* 4..8 rows per list page */
    char theme[16]; /* theme pack name, e.g. "dark-blue" */
    uint8_t log_level; /* USB console logs: 0=off 1=error 2=warn 3=info 4=debug */
} TriadaSettings;

typedef struct {
    int year, mon, day, hour, min, sec, wday; /* wday: 0=Sunday */
    bool valid;
} TriadaDateTime;

typedef struct {
    bool present;
    uint32_t free_mb;
    uint32_t total_mb;
} TriadaSdInfo;

/* Platform hooks — implemented by triada_board (ESP) or the host emulator. */
typedef struct {
    void* ctx;
    uint32_t (*millis)(void* ctx);
    void* (*fb_alloc)(void* ctx, size_t bytes); /* PSRAM on ESP, malloc on host */
    void (*fb_free)(void* ctx, void* ptr);
    bool (*get_datetime)(void* ctx, TriadaDateTime* dt);
    bool (*get_battery)(void* ctx, int* percent, float* volts, bool* charging);
    bool (*get_sd_info)(void* ctx, TriadaSdInfo* info);
    void (*get_mem)(void* ctx, uint32_t* heap_free, uint32_t* heap_largest, uint32_t* psram_free);
    const char* (*get_version)(void* ctx);
    void (*self_test)(void* ctx, char* out, size_t cap);
    void (*settings_changed)(void* ctx, const TriadaSettings* s);
    void (*factory_reset)(void* ctx);
    /* Optional custom desktop wallpaper: 320x170 RGB565, already dimmed by the
     * platform (NULL -> plain theme background). */
    const uint16_t* (*get_wallpaper)(void* ctx);
} TriadaUiPlatform;

typedef enum {
    TRIADA_APP_SUBGHZ = 0,
    TRIADA_APP_NRF24,
    TRIADA_APP_WIFI,
    TRIADA_APP_BLE,
    TRIADA_APP_IR,
    TRIADA_APP_FILES,
    TRIADA_APP_SYSTEM,
    TRIADA_APP_SELFTEST,
    TRIADA_APP_COUNT,
} TriadaAppId;

typedef struct TriadaUi TriadaUi;

TriadaUi* triada_ui_create(const TriadaUiPlatform* platform, const TriadaSettings* initial);
void triada_ui_destroy(TriadaUi* ui);

TriadaSettings* triada_ui_settings(TriadaUi* ui);
void triada_ui_set_settings(TriadaUi* ui, const TriadaSettings* s);

void triada_ui_input(TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev);

/* Advance animations/timers and render if something changed. Returns true when
 * the display framebuffer must be flushed. */
bool triada_ui_tick(TriadaUi* ui);
const uint16_t* triada_ui_framebuffer(const TriadaUi* ui);

void triada_ui_toast(TriadaUi* ui, const char* msg);
void triada_ui_time_changed(TriadaUi* ui);
void triada_ui_invalidate(TriadaUi* ui);

/* Swap the look: colours, metrics and font roles are all in TriadaTheme. */
void triada_ui_set_theme(TriadaUi* ui, const TriadaTheme* theme);

/* Human-readable name of a log level setting (0=off .. 4=debug). */
const char* triada_ui_log_level_name(uint8_t level);

/* Boot splash frame: draws the animated TriadaOS splash for time t_ms
 * (0..1400) on a 320x170 canvas using the given theme. */
void triada_ui_draw_splash(TriadaCanvas* c, uint32_t t_ms, const TriadaTheme* theme, const char* version);

#ifdef __cplusplus
}
#endif
