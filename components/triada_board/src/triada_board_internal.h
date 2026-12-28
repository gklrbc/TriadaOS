#pragma once

/* TriadaOS board layer — internal interfaces shared by the board source files. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "triada_board.h"

/* Display + backlight */
bool board_display_init(void);
void board_display_flush(const uint16_t* fb);
void board_backlight_duty(uint8_t duty);
void board_backlight_init(void);

/* Shared SPI2 bus (CC1101 / nRF24 / SD) */
bool board_spi_init(void);
void board_spi_lock_impl(void);
void board_spi_unlock_impl(void);
uint8_t board_spi_probe_cc1101(void);
uint8_t board_spi_probe_nrf24(void);

/* Input */
void board_input_init(void);

/* Battery ADC */
bool board_battery_init(void);
bool board_battery_read(int* pct, float* volts, bool* charging);

/* SD card */
bool board_sd_init(void);
bool board_sd_info_read(TriadaSdInfo* info);

/* Low power */
void board_enter_deep_sleep(void);
