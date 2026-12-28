/* ST7789 320x170 panel on the 8-bit i80 parallel bus + LEDC backlight.
 * Pin map and vendor init sequence mirror the proven Momentum T-Display S3
 * bring-up: D0..D7 = 39,40,41,42,45,46,47,48; WR 8; RD 9 (held HIGH); DC 7;
 * CS 6; RST 5; BL 38 (PWM, active high); PCLK 10 MHz; MADCTL MV|MX; GAP_Y 35. */

#include "triada_board_internal.h"

#include <string.h>

#include <driver/gpio.h>
#include <driver/ledc.h>
#include <esp_heap_caps.h>
#include <esp_lcd_io_i80.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

static const char* TAG = "TriadaBoardDisp";

#define PIN_LCD_WR 8
#define PIN_LCD_RD 9
#define PIN_LCD_DC 7
#define PIN_LCD_CS 6
#define PIN_LCD_RST 5
#define PIN_LCD_BL 38

#define LCD_H_RES 320
#define LCD_V_RES 170
#define LCD_PCLK_HZ (10 * 1000 * 1000)
#define STRIPE_HEIGHT 8

#define BL_LEDC_MODE LEDC_LOW_SPEED_MODE
#define BL_LEDC_TIMER LEDC_TIMER_0
#define BL_LEDC_CHANNEL LEDC_CHANNEL_0
#define BL_LEDC_FREQ_HZ 5000
#define BL_LEDC_RES LEDC_TIMER_8_BIT

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static uint16_t* s_stripe;
static SemaphoreHandle_t s_flush_sem;

static bool flush_done_cb(
    esp_lcd_panel_io_handle_t io,
    esp_lcd_panel_io_event_data_t* edata,
    void* user_ctx) {
    (void)io;
    (void)edata;
    (void)user_ctx;
    BaseType_t woken = pdFALSE;
    if(s_flush_sem) xSemaphoreGiveFromISR(s_flush_sem, &woken);
    return woken == pdTRUE;
}

void board_backlight_init(void) {
    /* Release any deep-sleep latch left on the backlight pin before LEDC owns it. */
    gpio_hold_dis((gpio_num_t)PIN_LCD_BL);

    ledc_timer_config_t timer = {
        .speed_mode = BL_LEDC_MODE,
        .duty_resolution = BL_LEDC_RES,
        .timer_num = BL_LEDC_TIMER,
        .freq_hz = BL_LEDC_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t err = ledc_timer_config(&timer);
    if(err != ESP_OK) {
        ESP_LOGW(TAG, "backlight timer config failed: %s", esp_err_to_name(err));
        return;
    }
    ledc_channel_config_t ch = {
        .speed_mode = BL_LEDC_MODE,
        .channel = BL_LEDC_CHANNEL,
        .timer_sel = BL_LEDC_TIMER,
        .intr_type = LEDC_INTR_DISABLE,
        .gpio_num = PIN_LCD_BL,
        .duty = 0,
        .hpoint = 0,
    };
    err = ledc_channel_config(&ch);
    if(err != ESP_OK) {
        ESP_LOGW(TAG, "backlight channel config failed: %s", esp_err_to_name(err));
    }
}

void board_backlight_duty(uint8_t duty) {
    ledc_set_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL, duty);
    ledc_update_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL);
}

bool board_display_init(void) {
    if(!s_flush_sem) s_flush_sem = xSemaphoreCreateBinary();
    s_stripe = heap_caps_malloc(LCD_H_RES * STRIPE_HEIGHT * sizeof(uint16_t), MALLOC_CAP_DMA);
    if(!s_flush_sem || !s_stripe) {
        ESP_LOGE(TAG, "no memory for display buffers");
        return false;
    }

    /* RD must stay HIGH: the panel is write-only and floating RD corrupts the bus. */
    gpio_config_t rd_cfg = {
        .pin_bit_mask = 1ULL << PIN_LCD_RD,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&rd_cfg);
    gpio_set_level((gpio_num_t)PIN_LCD_RD, 1);

    esp_lcd_i80_bus_handle_t bus = NULL;
    esp_lcd_i80_bus_config_t bus_cfg = {
        .dc_gpio_num = PIN_LCD_DC,
        .wr_gpio_num = PIN_LCD_WR,
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .data_gpio_nums = {39, 40, 41, 42, 45, 46, 47, 48},
        .bus_width = 8,
        .max_transfer_bytes = LCD_H_RES * STRIPE_HEIGHT * sizeof(uint16_t),
    };
    esp_err_t err = esp_lcd_new_i80_bus(&bus_cfg, &bus);
    if(err != ESP_OK) {
        ESP_LOGE(TAG, "i80 bus init failed: %s", esp_err_to_name(err));
        return false;
    }

    esp_lcd_panel_io_i80_config_t io_cfg = {
        .cs_gpio_num = PIN_LCD_CS,
        .pclk_hz = LCD_PCLK_HZ,
        .trans_queue_depth = 1,
        .on_color_trans_done = flush_done_cb,
        .user_ctx = NULL,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .dc_levels =
            {
                .dc_idle_level = 0,
                .dc_cmd_level = 0,
                .dc_dummy_level = 0,
                .dc_data_level = 1,
            },
        .flags =
            {
                .swap_color_bytes = 0, /* flush() sends big-endian bytes itself */
            },
    };
    err = esp_lcd_new_panel_io_i80(bus, &io_cfg, &s_io);
    if(err != ESP_OK) {
        ESP_LOGE(TAG, "i80 panel IO init failed: %s", esp_err_to_name(err));
        return false;
    }

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    err = esp_lcd_new_panel_st7789(s_io, &panel_cfg, &s_panel);
    if(err != ESP_OK) {
        ESP_LOGE(TAG, "ST7789 panel create failed: %s", esp_err_to_name(err));
        return false;
    }

    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_invert_color(s_panel, true);
    esp_lcd_panel_swap_xy(s_panel, true);
    esp_lcd_panel_mirror(s_panel, true, false);
    esp_lcd_panel_set_gap(s_panel, 0, 35);

    /* T-Display-S3 vendor gamma / power sequence: without it the picture is garbage. */
    static const struct {
        uint8_t cmd;
        uint8_t data[14];
        uint8_t len;
    } vendor_cmds[] = {
        {0x3A, {0x05}, 1},
        {0xB2, {0x0B, 0x0B, 0x00, 0x33, 0x33}, 5},
        {0xB7, {0x75}, 1},
        {0xBB, {0x28}, 1},
        {0xC0, {0x2C}, 1},
        {0xC2, {0x01}, 1},
        {0xC3, {0x1F}, 1},
        {0xC6, {0x13}, 1},
        {0xD0, {0xA7}, 1},
        {0xD0, {0xA4, 0xA1}, 2},
        {0xD6, {0xA1}, 1},
        {0xE0,
         {0xF0, 0x05, 0x0A, 0x06, 0x06, 0x03, 0x2B, 0x32, 0x43, 0x36, 0x11, 0x10, 0x2B, 0x32},
         14},
        {0xE1,
         {0xF0, 0x08, 0x0C, 0x0B, 0x09, 0x24, 0x2B, 0x22, 0x43, 0x38, 0x15, 0x16, 0x2F, 0x37},
         14},
    };
    for(size_t i = 0; i < sizeof(vendor_cmds) / sizeof(vendor_cmds[0]); i++) {
        esp_lcd_panel_io_tx_param(s_io, vendor_cmds[i].cmd, vendor_cmds[i].data, vendor_cmds[i].len);
    }
    const uint8_t colmod = 0x55; /* RGB565 */
    esp_lcd_panel_io_tx_param(s_io, 0x3A, &colmod, 1);
    esp_lcd_panel_io_tx_param(s_io, 0x13 /* NORON */, NULL, 0);
    esp_lcd_panel_disp_on_off(s_panel, true);

    ESP_LOGI(TAG, "ST7789 i80 %dx%d ready (PCLK %d Hz)", LCD_H_RES, LCD_V_RES, LCD_PCLK_HZ);
    return true;
}

void board_display_flush(const uint16_t* fb) {
    if(!s_panel || !s_stripe || !fb) return;
    for(int y = 0; y < LCD_V_RES; y += STRIPE_HEIGHT) {
        int rows = LCD_V_RES - y;
        if(rows > STRIPE_HEIGHT) rows = STRIPE_HEIGHT;
        const uint16_t* src = fb + (size_t)y * LCD_H_RES;
        const int n = rows * LCD_H_RES;
        /* Panel takes RGB565 high byte first on the 8-bit bus. */
        for(int i = 0; i < n; i++) {
            uint16_t v = src[i];
            s_stripe[i] = (uint16_t)((v >> 8) | (v << 8));
        }
        xSemaphoreTake(s_flush_sem, 0);
        esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, 0, y, LCD_H_RES, y + rows, s_stripe);
        if(err != ESP_OK) {
            ESP_LOGW(TAG, "draw_bitmap failed: %s", esp_err_to_name(err));
            return;
        }
        if(xSemaphoreTake(s_flush_sem, pdMS_TO_TICKS(250)) != pdTRUE) {
            ESP_LOGW(TAG, "flush timeout at y=%d", y);
            return;
        }
    }
}
