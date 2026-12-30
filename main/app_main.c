/* TriadaOS entry point: board bring-up, UI platform hooks and the main loop. */

#include <stdio.h>
#include <string.h>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs_flash.h>

#include "triada_apps.h"
#include "triada_board.h"
#include "triada_ir.h"
#include "triada_ui.h"

static const char* TAG = "TriadaOS";

/* Human-readable esp_reset_reason() (why the chip restarted before this boot). */
static const char* reset_reason_name(esp_reset_reason_t r) {
    switch(r) {
    case ESP_RST_POWERON:
        return "power-on";
    case ESP_RST_EXT:
        return "external";
    case ESP_RST_SW:
        return "software";
    case ESP_RST_PANIC:
        return "panic";
    case ESP_RST_INT_WDT:
        return "int-wdt";
    case ESP_RST_TASK_WDT:
        return "task-wdt";
    case ESP_RST_WDT:
        return "wdt";
    case ESP_RST_DEEPSLEEP:
        return "deep-sleep";
    case ESP_RST_BROWNOUT:
        return "brownout";
    case ESP_RST_SDIO:
        return "sdio";
    case ESP_RST_USB:
        return "usb";
    case ESP_RST_JTAG:
        return "jtag";
    case ESP_RST_EFUSE:
        return "efuse";
    case ESP_RST_PWR_GLITCH:
        return "power-glitch";
    case ESP_RST_CPU_LOCKUP:
        return "cpu-lockup";
    default:
        return "unknown";
    }
}

static TriadaSettings s_settings;

static void apply_log_level(uint8_t level) {
    static const esp_log_level_t k_map[5] = {
        ESP_LOG_NONE, ESP_LOG_ERROR, ESP_LOG_WARN, ESP_LOG_INFO, ESP_LOG_DEBUG};
    esp_log_level_set("*", k_map[level > 4 ? 3 : level]);
}

/* ---- UI platform hooks ---- */

static uint32_t hook_millis(void* ctx) {
    (void)ctx;
    return triada_board_millis();
}

static void* hook_fb_alloc(void* ctx, size_t bytes) {
    (void)ctx;
    void* p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!p) p = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return p;
}

static void hook_fb_free(void* ctx, void* ptr) {
    (void)ctx;
    heap_caps_free(ptr);
}

static bool hook_get_datetime(void* ctx, TriadaDateTime* dt) {
    (void)ctx;
    return triada_board_datetime(dt);
}

static bool hook_get_battery(void* ctx, int* pct, float* volts, bool* charging) {
    (void)ctx;
    return triada_board_battery(pct, volts, charging);
}

static bool hook_get_sd_info(void* ctx, TriadaSdInfo* info) {
    (void)ctx;
    return triada_board_sd_info(info);
}

static void hook_get_mem(void* ctx, uint32_t* heap_free, uint32_t* heap_largest, uint32_t* psram_free) {
    (void)ctx;
    triada_board_mem(heap_free, heap_largest, psram_free);
}

static const char* hook_get_version(void* ctx) {
    (void)ctx;
    return TRIADAOS_VERSION;
}

static void hook_self_test(void* ctx, char* out, size_t cap) {
    (void)ctx;
    triada_board_self_test(out, cap);
}

static void hook_settings_changed(void* ctx, const TriadaSettings* s) {
    (void)ctx;
    if(!s) return;
    s_settings = *s;
    apply_log_level(s->log_level);
    triada_board_settings_save(s);
    triada_board_set_backlight(s->brightness);
}

static void hook_factory_reset(void* ctx) {
    (void)ctx;
    triada_board_factory_reset();
}

static const uint16_t* hook_get_wallpaper(void* ctx) {
    (void)ctx;
    return triada_board_wallpaper();
}

/* Animated boot splash: emblem spins up, wordmark + version + progress bar. */
static void show_splash(const TriadaSettings* s) {
    const size_t bytes = (size_t)TRIADA_SCREEN_W * TRIADA_SCREEN_H * sizeof(uint16_t);
    uint16_t* fb = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!fb) fb = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if(!fb) return;
    TriadaCanvas c;
    gfx_init(&c, fb, TRIADA_SCREEN_W, TRIADA_SCREEN_H);
    const TriadaTheme* th = triada_theme_by_name(s ? s->theme : NULL);
    const uint32_t dur = 1400u;
    for(uint32_t t = 0; t <= dur; t += 60u) {
        triada_ui_draw_splash(&c, t, th, TRIADAOS_VERSION);
        triada_board_flush(fb);
        vTaskDelay(pdMS_TO_TICKS(45));
    }
    heap_caps_free(fb);
}

void app_main(void) {
    /* Blaster LEDs are active-high: drive GPIO17 low right away so they never
     * glow while idle (before NVS/display init). */
    triada_ir_hw_init();
    esp_err_t nvs = nvs_flash_init();
    if(nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    if(!triada_board_init()) {
        ESP_LOGE(TAG, "display bring-up failed");
    }

    triada_board_settings_load(&s_settings);
    apply_log_level(s_settings.log_level);
    triada_apps_register();
    ESP_LOGI(TAG, "TriadaOS %s: brightness=%u dim=%us sleep=%us rows=%u theme=%s", TRIADAOS_VERSION,
             (unsigned)s_settings.brightness, (unsigned)s_settings.dim_sec,
             (unsigned)s_settings.sleep_sec, (unsigned)s_settings.list_rows, s_settings.theme);

    triada_board_set_backlight(s_settings.brightness);
    show_splash(&s_settings);

    TriadaUiPlatform platform = {
        .ctx = NULL,
        .millis = hook_millis,
        .fb_alloc = hook_fb_alloc,
        .fb_free = hook_fb_free,
        .get_datetime = hook_get_datetime,
        .get_battery = hook_get_battery,
        .get_sd_info = hook_get_sd_info,
        .get_mem = hook_get_mem,
        .get_version = hook_get_version,
        .self_test = hook_self_test,
        .settings_changed = hook_settings_changed,
        .factory_reset = hook_factory_reset,
        .get_wallpaper = hook_get_wallpaper,
    };

    TriadaUi* ui = triada_ui_create(&platform, &s_settings);
    if(!ui) {
        ESP_LOGE(TAG, "UI allocation failed");
        return;
    }
    const esp_reset_reason_t rst = esp_reset_reason();
    ESP_LOGI(TAG, "reset reason=%d (%s), free heap=%u, psram=%u, main stack headroom=%u B", (int)rst,
             reset_reason_name(rst), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    /* Momentum's Dual Boot installs TriadaOS through esp_ota_set_boot_partition()
     * and its bootloader has CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y: an image that
     * never confirms itself is rolled back to Momentum on the next reset (even a
     * watchdog/brownout reboot). Confirm once the UI is up so TriadaOS stays the
     * boot target across resets and power cycles. */
    const esp_err_t ota_ok = esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGI(TAG, "OTA image confirm: %s",
             (ota_ok == ESP_OK) ? "ok" : esp_err_to_name(ota_ok));
    triada_board_flush(triada_ui_framebuffer(ui));
    if(rst == ESP_RST_PANIC || rst == ESP_RST_INT_WDT || rst == ESP_RST_TASK_WDT ||
       rst == ESP_RST_WDT || rst == ESP_RST_BROWNOUT || rst == ESP_RST_PWR_GLITCH ||
       rst == ESP_RST_CPU_LOCKUP) {
        char rmsg[48];
        snprintf(rmsg, sizeof(rmsg), "Last reset: %s", reset_reason_name(rst));
        triada_ui_toast(ui, rmsg);
    }

    bool low_bat_warn = false;
    uint32_t low_bat_ms = 0;
    uint32_t last_stat_ms = triada_board_millis();

    while(1) {
        TriadaKey key;
        TriadaKeyEvent ev;
        while(triada_board_poll_input(&key, &ev)) {
            triada_ui_input(ui, key, ev);
        }

        const TriadaSettings* cur = triada_ui_settings(ui);
        if(cur) triada_board_idle_tick(cur);

        /* Low charge: show a warning and go to deep sleep (unless charging). */
        int pct = -1;
        float volts = 0.0f;
        bool charging = false;
        if(triada_board_battery(&pct, &volts, &charging) && pct >= 0) {
            if(pct <= 5 && !charging) {
                uint32_t now = triada_board_millis();
                if(!low_bat_warn) {
                    low_bat_warn = true;
                    low_bat_ms = now;
                    triada_ui_toast(ui, "Low battery! Sleeping...");
                    triada_ui_invalidate(ui);
                } else if((now - low_bat_ms) >= 2500u) {
                    ESP_LOGW(TAG, "battery %d%% - entering deep sleep", pct);
                    triada_board_sleep_now();
                }
            } else if(pct > 8 || charging) {
                low_bat_warn = false;
            }
        }

        if(triada_ui_tick(ui)) {
            triada_board_flush(triada_ui_framebuffer(ui));
        }
        /* Periodic health line over USB-Serial-JTAG (min stack headroom seen). */
        uint32_t now_ms = triada_board_millis();
        if((now_ms - last_stat_ms) >= 300000u) {
            last_stat_ms = now_ms;
            ESP_LOGI(TAG, "health: stack headroom=%u B, heap=%u B",
                     (unsigned)uxTaskGetStackHighWaterMark(NULL),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        }
        vTaskDelay(pdMS_TO_TICKS(4));
    }
}
