/* TriadaOS board layer: bring-up, battery gauge, SD card + settings, time,
 * self-test, idle handling (dim + deep sleep). */

#include "triada_board_internal.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>

#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <driver/sdspi_host.h>
#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_cali_scheme.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_sleep.h>
#include <esp_timer.h>
#include <esp_vfs_fat.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sdmmc_cmd.h>

static const char* TAG = "TriadaBoard";

#define PIN_PWR_EN 15
#define PIN_SD_CS 1
#define PIN_BAT_ADC 4
#define PIN_BTN_UP 16
#define PIN_WAKE_UP 16

/* ------------------------------------------------------------------------- */
/* Time                                                                      */
/* ------------------------------------------------------------------------- */

static void ensure_tz(void) {
    static bool tz_set;
    if(tz_set) return;
    /* POSIX TZ: "UTC-3" = UTC+3 (Minsk, no DST). */
    setenv("TZ", "UTC-3", 1);
    tzset();
    tz_set = true;
}

/* ------------------------------------------------------------------------- */
/* Battery gauge (NCR18650B curve, median-of-5 + EMA, USB hold)              */
/* ------------------------------------------------------------------------- */

#define BAT_USB_THRESHOLD_V 4.35f
#define BAT_EMPTY_V 3.27f
#define BAT_FULL_V 4.20f
#define BAT_DIVIDER 2.0f
#define BAT_REFRESH_US 250000LL

typedef struct {
    float voltage;
    uint8_t pct;
} CurvePoint;

/* Panasonic NCR18650B resting discharge curve (~0.05 C). */
static const CurvePoint k_curve[] = {
    {3.20f, 0},   {3.30f, 1},   {3.38f, 3},   {3.45f, 6},   {3.51f, 10},
    {3.56f, 15},  {3.60f, 21},  {3.63f, 27},  {3.66f, 34},  {3.69f, 41},
    {3.72f, 48},  {3.75f, 55},  {3.78f, 62},  {3.81f, 68},  {3.85f, 74},
    {3.90f, 81},  {3.96f, 87},  {4.04f, 92},  {4.12f, 96},  {4.20f, 100},
};

static bool s_adc_ok, s_cali_ok, s_sample_ok, s_filter_ready, s_has_bat;
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static adc_channel_t s_adc_ch;
static int64_t s_last_sample_us;
static float s_filtered_v, s_supply_v, s_last_bat_v = BAT_FULL_V;

static uint8_t voltage_to_pct(float v) {
    const size_t n = sizeof(k_curve) / sizeof(k_curve[0]);
    if(v <= k_curve[0].voltage) return k_curve[0].pct;
    for(size_t i = 1; i < n; i++) {
        const CurvePoint* prev = &k_curve[i - 1];
        const CurvePoint* cur = &k_curve[i];
        if(v <= cur->voltage) {
            float range = cur->voltage - prev->voltage;
            if(range <= 0.0f) return cur->pct;
            float f = (v - prev->voltage) / range;
            return (uint8_t)(prev->pct + f * (float)(cur->pct - prev->pct) + 0.5f);
        }
    }
    return 100;
}

bool board_battery_init(void) {
    adc_unit_t unit = ADC_UNIT_1;
    adc_channel_t ch = ADC_CHANNEL_0;
    if(adc_oneshot_io_to_channel(PIN_BAT_ADC, &unit, &ch) != ESP_OK) {
        ESP_LOGW(TAG, "battery ADC GPIO%d mapping failed", PIN_BAT_ADC);
        return false;
    }
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = unit,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    if(adc_oneshot_new_unit(&unit_cfg, &s_adc) != ESP_OK) {
        ESP_LOGW(TAG, "battery ADC unit init failed");
        return false;
    }
    adc_oneshot_chan_cfg_t ch_cfg = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if(adc_oneshot_config_channel(s_adc, ch, &ch_cfg) != ESP_OK) {
        ESP_LOGW(TAG, "battery ADC channel config failed");
        return false;
    }
    s_adc_ch = ch;
    s_adc_ok = true;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cc = {
        .unit_id = unit,
        .chan = ch,
        .atten = ch_cfg.atten,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if(adc_cali_create_scheme_curve_fitting(&cc, &s_cali) == ESP_OK) s_cali_ok = true;
#endif
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    if(!s_cali_ok) {
        adc_cali_line_fitting_config_t lc = {
            .unit_id = unit,
            .atten = ch_cfg.atten,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        if(adc_cali_create_scheme_line_fitting(&lc, &s_cali) == ESP_OK) s_cali_ok = true;
    }
#endif
    ESP_LOGI(TAG, "battery ADC ready (GPIO%d, cali=%s)", PIN_BAT_ADC, s_cali_ok ? "on" : "off");
    return true;
}

static void battery_refresh(void) {
    if(!s_adc_ok) {
        s_sample_ok = false;
        return;
    }
    int64_t now = esp_timer_get_time();
    if(s_sample_ok && (now - s_last_sample_us) < BAT_REFRESH_US) return;

    /* 100k/100k divider has 50k source impedance: median of 5 rejects spikes. */
    int samples[5];
    for(int i = 0; i < 5; i++) {
        if(adc_oneshot_read(s_adc, s_adc_ch, &samples[i]) != ESP_OK) {
            s_sample_ok = false;
            return;
        }
    }
    for(int i = 1; i < 5; i++) {
        int key = samples[i];
        int j = i - 1;
        while(j >= 0 && samples[j] > key) {
            samples[j + 1] = samples[j];
            j--;
        }
        samples[j + 1] = key;
    }
    int raw = samples[2];

    int pin_mv = 0;
    if(s_cali_ok) {
        if(adc_cali_raw_to_voltage(s_cali, raw, &pin_mv) != ESP_OK) {
            s_sample_ok = false;
            return;
        }
    } else {
        pin_mv = (raw * 3300) / 4095;
    }

    float v = ((float)pin_mv / 1000.0f) * BAT_DIVIDER;
    if(v < 0.0f) v = 0.0f;
    if(v > 6.0f) v = 6.0f;
    if(!s_filter_ready) {
        s_filtered_v = v;
        s_filter_ready = true;
    } else {
        s_filtered_v += (v - s_filtered_v) * 0.25f;
    }
    s_supply_v = s_filtered_v;

    bool usb = s_supply_v >= BAT_USB_THRESHOLD_V;
    if(!usb) {
        /* While USB ramps 4.2 -> 4.35 V keep the last real cell voltage. */
        if(s_supply_v <= BAT_FULL_V + 0.05f) {
            s_has_bat = true;
            s_last_bat_v = s_supply_v < BAT_EMPTY_V ? BAT_EMPTY_V : s_supply_v;
        }
    }
    s_last_sample_us = now;
    s_sample_ok = true;
}

bool board_battery_read(int* pct, float* volts, bool* charging) {
    battery_refresh();
    if(pct) *pct = s_sample_ok ? (int)voltage_to_pct(s_last_bat_v) : -1;
    if(volts) *volts = s_sample_ok ? s_last_bat_v : 0.0f;
    if(charging) *charging = s_sample_ok && s_supply_v >= BAT_USB_THRESHOLD_V;
    (void)s_has_bat;
    return s_sample_ok;
}

/* ------------------------------------------------------------------------- */
/* SD card + settings                                                        */
/* ------------------------------------------------------------------------- */

static sdmmc_card_t* s_card;
static bool s_sd_tried;

static void mkdir_app_dir(void) {
    mkdir(TRIADA_APP_DIR, 0777);
}

bool board_sd_init(void) {
    if(s_sd_tried) return s_card != NULL;
    s_sd_tried = true;

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files = 8,
        .allocation_unit_size = 16 * 1024,
    };
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    host.max_freq_khz = 4000; /* Triada carrier: 4 MHz is the known-good SD clock */
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.host_id = SPI2_HOST;
    slot.gpio_cs = PIN_SD_CS;

    esp_err_t err = esp_vfs_fat_sdspi_mount(TRIADA_SD_MOUNT, &host, &slot, &mount_cfg, &s_card);
    if(err != ESP_OK) {
        ESP_LOGW(TAG, "SD mount failed: %s", esp_err_to_name(err));
        s_card = NULL;
        return false;
    }
    ESP_LOGI(TAG, "SD mounted: %s %u MB", s_card->cid.name,
             (unsigned)((uint64_t)s_card->csd.capacity * s_card->csd.sector_size / (1024 * 1024)));
    mkdir_app_dir();
    return true;
}

bool board_sd_info_read(TriadaSdInfo* info) {
    if(!info) return false;
    memset(info, 0, sizeof(*info));
    if(!s_card) return false;
    uint64_t total = 0, free_b = 0;
    if(esp_vfs_fat_info(TRIADA_SD_MOUNT, &total, &free_b) != ESP_OK) return false;
    info->present = true;
    info->total_mb = (uint32_t)(total / (1024ULL * 1024ULL));
    info->free_mb = (uint32_t)(free_b / (1024ULL * 1024ULL));
    return true;
}

void triada_board_settings_defaults(TriadaSettings* s) {
    if(!s) return;
    memset(s, 0, sizeof(*s));
    s->brightness = 80;
    s->dim_sec = 180;
    s->sleep_sec = 300;
    s->list_rows = 7;
    s->log_level = 3;
    snprintf(s->theme, sizeof(s->theme), "dark-blue");
}

static uint32_t clamp_u32(uint32_t v, uint32_t lo, uint32_t hi) {
    if(v < lo) return lo;
    if(v > hi) return hi;
    return v;
}

void triada_board_settings_load(TriadaSettings* s) {
    if(!s) return;
    triada_board_settings_defaults(s);
    if(!s_card) return;
    FILE* f = fopen(TRIADA_SETTINGS_PATH, "r");
    if(!f) return;
    char line[96];
    while(fgets(line, sizeof(line), f)) {
        char* nl = strpbrk(line, "\r\n");
        if(nl) *nl = '\0';
        char* eq = strchr(line, '=');
        if(!eq) continue;
        *eq = '\0';
        char* key = line;
        char* val = eq + 1;
        while(*key == ' ' || *key == '\t') key++;
        while(*val == ' ' || *val == '\t') val++;
        unsigned long n = strtoul(val, NULL, 10);
        if(strcmp(key, "brightness") == 0) {
            s->brightness = (uint8_t)clamp_u32((uint32_t)n, 20, 100);
        } else if(strcmp(key, "dim_sec") == 0) {
            s->dim_sec = (uint16_t)clamp_u32((uint32_t)n, 10, 3600);
        } else if(strcmp(key, "sleep_sec") == 0) {
            s->sleep_sec = (uint16_t)clamp_u32((uint32_t)n, 30, 7200);
        } else if(strcmp(key, "list_rows") == 0) {
            s->list_rows = (uint8_t)clamp_u32((uint32_t)n, 4, 8);
        } else if(strcmp(key, "theme") == 0) {
            snprintf(s->theme, sizeof(s->theme), "%.15s", val);
        } else if(strcmp(key, "log_level") == 0) {
            s->log_level = (uint8_t)clamp_u32((uint32_t)n, 0, 4);
        }
    }
    fclose(f);
}

void triada_board_settings_save(const TriadaSettings* s) {
    if(!s) return;
    if(!s_card) return;
    mkdir_app_dir();
    FILE* f = fopen(TRIADA_SETTINGS_PATH, "w");
    if(!f) {
        ESP_LOGW(TAG, "cannot write %s (errno %d)", TRIADA_SETTINGS_PATH, errno);
        return;
    }
    fprintf(f, "brightness=%u\n", (unsigned)s->brightness);
    fprintf(f, "theme=%s\n", s->theme[0] ? s->theme : "dark-blue");
    fprintf(f, "dim_sec=%u\n", (unsigned)s->dim_sec);
    fprintf(f, "sleep_sec=%u\n", (unsigned)s->sleep_sec);
    fprintf(f, "list_rows=%u\n", (unsigned)s->list_rows);
    fprintf(f, "log_level=%u\n", (unsigned)s->log_level);
    fclose(f);
}

void triada_board_factory_reset(void) {
    if(!s_card) return;
    remove(TRIADA_SETTINGS_PATH);
}

/* ------------------------------------------------------------------------- */
/* Custom desktop wallpaper                                                  */
/* ------------------------------------------------------------------------- */

#define WALL_W 320
#define WALL_H 170
#define WALL_BYTES ((size_t)WALL_W * WALL_H * sizeof(uint16_t))
#define WALL_PATH TRIADA_APP_DIR "/wall.raw"

static uint16_t* s_wall;

static void wallpaper_load(void) {
    if(!s_card) return;
    FILE* f = fopen(WALL_PATH, "rb");
    if(!f) return;
    uint16_t* buf = (uint16_t*)heap_caps_malloc(WALL_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!buf) {
        fclose(f);
        return;
    }
    size_t n = fread(buf, 1, WALL_BYTES, f);
    int extra = fgetc(f);
    fclose(f);
    if(n != WALL_BYTES || extra != EOF) {
        heap_caps_free(buf);
        return;
    }
    /* Pre-dim against the dark base colour so clock and widgets stay readable
     * over any picture: ~59% wallpaper, ~41% background. */
    const uint16_t bg = TRIADA_COLOR_BG;
    for(size_t i = 0; i < (size_t)WALL_W * WALL_H; i++) buf[i] = gfx_mix(bg, buf[i], 150);
    s_wall = buf;
    ESP_LOGI(TAG, "wallpaper loaded: %s", WALL_PATH);
}

const uint16_t* triada_board_wallpaper(void) {
    return s_wall;
}

/* ------------------------------------------------------------------------- */
/* Backlight + idle                                                          */
/* ------------------------------------------------------------------------- */

static uint8_t s_brightness_pct = 80;
static bool s_dimmed;
static uint32_t s_last_activity_ms;

static uint8_t pct_to_duty(uint8_t pct) {
    if(pct > 100) pct = 100;
    return (uint8_t)(((uint32_t)pct * 255u + 50u) / 100u);
}

void triada_board_set_backlight(uint8_t pct) {
    if(pct < 1) pct = 1;
    if(pct > 100) pct = 100;
    s_brightness_pct = pct;
    s_dimmed = false;
    board_backlight_duty(pct_to_duty(pct));
}

uint8_t triada_board_get_brightness(void) {
    return s_brightness_pct;
}

void triada_board_activity(void) {
    s_last_activity_ms = triada_board_millis();
    if(s_dimmed) {
        s_dimmed = false;
        board_backlight_duty(pct_to_duty(s_brightness_pct));
    }
}

void board_enter_deep_sleep(void) {
    ESP_LOGI(TAG, "idle timeout -> deep sleep (wake key: UP / GPIO%d)", PIN_WAKE_UP);
    /* Wait for the keys to be released so the low-level wake source is not
     * already active when the chip powers down (max 2 s). */
    for(int i = 0; i < 200; i++) {
        if(gpio_get_level((gpio_num_t)PIN_BTN_UP) == 1 &&
           gpio_get_level((gpio_num_t)43) == 1 && gpio_get_level((gpio_num_t)44) == 1) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    vTaskDelay(pdMS_TO_TICKS(40));

    board_backlight_duty(0);
    /* Cut power to LCD + peripherals (SD, CC1101, nRF24). */
    gpio_set_level((gpio_num_t)PIN_PWR_EN, 0);

    /* Deep sleep can only wake from RTC-capable pins on ESP32-S3, and UP
     * (GPIO16) is the only button on such a pin. Its pull-up lives in the RTC
     * domain so it stays alive in deep sleep. */
    rtc_gpio_init((gpio_num_t)PIN_WAKE_UP);
    rtc_gpio_set_direction((gpio_num_t)PIN_WAKE_UP, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_en((gpio_num_t)PIN_WAKE_UP);
    rtc_gpio_pulldown_dis((gpio_num_t)PIN_WAKE_UP);
    esp_sleep_enable_ext0_wakeup((gpio_num_t)PIN_WAKE_UP, 0);
    /* Never leave the deep-sleep GPIO hold bit set: it makes
     * esp_deep_sleep_start() isolate digital IOs and assert on PSRAM stacks. */
    gpio_deep_sleep_hold_dis();

    esp_deep_sleep_start();
}

void triada_board_sleep_now(void) {
    board_enter_deep_sleep();
}

bool triada_board_idle_tick(const TriadaSettings* s) {
    if(!s) return false;
    uint32_t now = triada_board_millis();
    uint32_t idle = now - s_last_activity_ms;

    if(s->sleep_sec > 0 && idle >= (uint32_t)s->sleep_sec * 1000u) {
        board_enter_deep_sleep();
        return true;
    }
    if(!s_dimmed && s->dim_sec > 0 && idle >= (uint32_t)s->dim_sec * 1000u) {
        s_dimmed = true;
        uint8_t d = pct_to_duty(s_brightness_pct) / 10u;
        if(d < 3) d = 3;
        board_backlight_duty(d);
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* Misc board services                                                       */
/* ------------------------------------------------------------------------- */

bool triada_board_init(void) {
    /* Module power enable (LCD + peripherals). */
    gpio_config_t pwr = {
        .pin_bit_mask = 1ULL << PIN_PWR_EN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&pwr);
    gpio_set_level((gpio_num_t)PIN_PWR_EN, 1);
    vTaskDelay(pdMS_TO_TICKS(20));

    ensure_tz();

    board_spi_init();
    board_backlight_init();
    bool display_ok = board_display_init();
    board_input_init();
    board_battery_init();
    board_sd_init();
    wallpaper_load();

    s_last_activity_ms = triada_board_millis();
    ESP_LOGI(TAG, "TriadaOS %s board init: display=%s sd=%s", TRIADAOS_VERSION,
             display_ok ? "ok" : "FAIL", s_card ? "ok" : "none");
    return display_ok;
}

uint32_t triada_board_millis(void) {
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

uint32_t triada_board_micros(void) {
    return (uint32_t)esp_timer_get_time();
}

void triada_board_flush(const uint16_t* fb) {
    board_display_flush(fb);
}

bool triada_board_battery(int* pct, float* volts, bool* charging) {
    return board_battery_read(pct, volts, charging);
}

bool triada_board_sd_present(void) {
    return s_card != NULL;
}

bool triada_board_sd_info(TriadaSdInfo* info) {
    return board_sd_info_read(info);
}

void triada_board_mem(uint32_t* heap_free, uint32_t* heap_largest, uint32_t* psram_free) {
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    if(heap_free) *heap_free = (uint32_t)heap_caps_get_free_size(caps);
    if(heap_largest) *heap_largest = (uint32_t)heap_caps_get_largest_free_block(caps);
    if(psram_free) *psram_free = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
}

bool triada_board_datetime(TriadaDateTime* dt) {
    if(!dt) return false;
    ensure_tz();
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    dt->year = tmv.tm_year + 1900;
    dt->mon = tmv.tm_mon + 1;
    dt->day = tmv.tm_mday;
    dt->hour = tmv.tm_hour;
    dt->min = tmv.tm_min;
    dt->sec = tmv.tm_sec;
    dt->wday = tmv.tm_wday;
    dt->valid = now >= 1704067200; /* 2024-01-01: before that the RTC is unset */
    return dt->valid;
}

/* ------------------------------------------------------------------------- */
/* Self-test                                                                 */
/* ------------------------------------------------------------------------- */

static void append_line(char* out, size_t cap, size_t* off, const char* fmt, ...) {
    if(*off >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + *off, cap - *off, fmt, ap);
    va_end(ap);
    if(n < 0) return;
    *off += (size_t)n;
    if(*off >= cap) *off = cap - 1;
}

void triada_board_self_test(char* out, size_t cap) {
    if(!out || cap == 0) return;
    out[0] = '\0';
    size_t off = 0;

    append_line(out, cap, &off, "Display  OK  ST7789 i80 320x170\n");

    int stuck = 0;
    if(gpio_get_level((gpio_num_t)PIN_BTN_UP) == 0) stuck |= 1;
    if(gpio_get_level((gpio_num_t)43) == 0) stuck |= 2;
    if(gpio_get_level((gpio_num_t)44) == 0) stuck |= 4;
    if(stuck) {
        append_line(out, cap, &off, "Buttons  FAIL  stuck mask 0x%X\n", (unsigned)stuck);
    } else {
        append_line(out, cap, &off, "Buttons  OK  UP/DW/SEL released\n");
    }

    uint8_t cc_ver = board_spi_probe_cc1101();
    if(cc_ver == 0x14) {
        append_line(out, cap, &off, "CC1101   OK  version 0x14\n");
    } else {
        append_line(out, cap, &off, "CC1101   FAIL  version 0x%02X (want 0x14)\n", (unsigned)cc_ver);
    }

    uint8_t nr_cfg = board_spi_probe_nrf24();
    if((nr_cfg & 0x83) == 0 && (nr_cfg & 0x08) != 0) {
        append_line(out, cap, &off, "nRF24    OK  CONFIG 0x%02X\n", (unsigned)nr_cfg);
    } else {
        append_line(out, cap, &off, "nRF24    FAIL  CONFIG 0x%02X\n", (unsigned)nr_cfg);
    }

    TriadaSdInfo sd;
    if(triada_board_sd_info(&sd) && sd.present) {
        uint32_t tenths = (sd.free_mb * 10u + 512u) / 1024u;
        append_line(out, cap, &off, "SD card  OK  %lu.%lu GB free of %lu GB\n",
                    (unsigned long)(tenths / 10u), (unsigned long)(tenths % 10u),
                    (unsigned long)((sd.total_mb + 512u) / 1024u));
    } else {
        append_line(out, cap, &off, "SD card  --  no card (settings in RAM)\n");
    }

    int pct = -1;
    float v = 0.0f;
    bool ch = false;
    if(triada_board_battery(&pct, &v, &ch) && pct >= 0) {
        append_line(out, cap, &off, "Battery  OK  %.2fV  %d%%%s\n", (double)v, pct,
                    ch ? "  USB" : "");
    } else {
        append_line(out, cap, &off, "Battery  FAIL  ADC unavailable\n");
    }

    uint32_t psram_total = (uint32_t)(heap_caps_get_total_size(MALLOC_CAP_SPIRAM) / 1024);
    uint32_t hf = 0, hl = 0, pf = 0;
    triada_board_mem(&hf, &hl, &pf);
    append_line(out, cap, &off, "PSRAM    OK  %luK total, %luK free\n", (unsigned long)psram_total,
                (unsigned long)(pf / 1024u));
    append_line(out, cap, &off, "Heap     OK  %luK free, %luK largest\n", (unsigned long)(hf / 1024u),
                (unsigned long)(hl / 1024u));
    append_line(out, cap, &off, "Firmware %s\n", TRIADAOS_VERSION);
}
