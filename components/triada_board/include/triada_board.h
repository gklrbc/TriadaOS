#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "triada_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TRIADAOS_VERSION "v0.2.0"

/* The card is mounted at /sdcard; folders are at the card root, matching the
 * Momentum/Flipper layout seen on a PC (F:\firmware, F:\subghz, F:\infrared). */
#define TRIADA_SD_MOUNT "/sdcard"
#define TRIADA_APP_DIR "/sdcard/triadaos"
#define TRIADA_SETTINGS_PATH "/sdcard/triadaos/settings.cfg"
#define TRIADA_WIFI_CREDS_PATH "/sdcard/triadaos/wifi.txt"

/* Initialise power enable, shared SPI2 bus, display (i80 ST7789), backlight,
 * buttons, battery ADC, SD card. Returns true if the display came up. */
bool triada_board_init(void);

uint32_t triada_board_millis(void);
uint32_t triada_board_micros(void);

/* Display: flush a 320x170 RGB565 framebuffer (row-major, little-endian). */
void triada_board_flush(const uint16_t* fb);
void triada_board_set_backlight(uint8_t pct);
uint8_t triada_board_get_brightness(void);

/* Input: call often from the main loop; returns one event at a time. */
bool triada_board_poll_input(TriadaKey* key, TriadaKeyEvent* ev);

/* Battery gauge (NCR18650B curve, median + EMA filtered, USB hold). */
bool triada_board_battery(int* pct, float* volts, bool* charging);

/* SD card */
bool triada_board_sd_present(void);
bool triada_board_sd_info(TriadaSdInfo* info);

/* Custom desktop wallpaper from /sdcard/triadaos/wall.raw (320x170 RGB565,
 * pre-dimmed); NULL when the file is missing or not exactly the right size. */
const uint16_t* triada_board_wallpaper(void);

/* Memory info */
void triada_board_mem(uint32_t* heap_free, uint32_t* heap_largest, uint32_t* psram_free);

/* Local date/time (UTC+3) */
bool triada_board_datetime(TriadaDateTime* dt);

/* Settings stored on SD (/sdcard/ext/triadaos/settings.cfg); defaults without SD. */
void triada_board_settings_defaults(TriadaSettings* s);
void triada_board_settings_load(TriadaSettings* s);
void triada_board_settings_save(const TriadaSettings* s);
void triada_board_factory_reset(void);

/* Self-test report (newline separated, "OK"/"FAIL" markers for colouring). */
void triada_board_self_test(char* out, size_t cap);

/* Idle handling: dim backlight after dim_sec, deep sleep after sleep_sec.
 * Any key press wakes the dimmed display; from deep sleep UP wakes the chip. */
void triada_board_activity(void);
bool triada_board_idle_tick(const TriadaSettings* s);

/* Enter deep sleep immediately (wake key: UP). Does not return. */
void triada_board_sleep_now(void);

/* SPI transports for backend components (shared SPI2 bus, hardware CS). */
bool triada_board_nrf24_spi_txrx(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len);
void triada_board_nrf24_ce(void* ctx, bool level);
bool triada_board_cc1101_spi_txrx(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len);
void triada_board_delay_us(void* ctx, uint32_t us);

/* Hold the shared SPI bus across a burst (e.g. one jammer step); recursive per task. */
void triada_board_spi_lock(void);
void triada_board_spi_unlock(void);

#ifdef __cplusplus
}
#endif
