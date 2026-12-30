/* Shared SPI2 bus: SCK 12, MOSI 11, MISO 13.
 * Devices: CC1101 (CSN 2, GDO0 21), nRF24L01+ (CSN 10, CE 3), microSD (CS 1, SDSPI).
 * The board owns the bus mutex; backend components get CS-framed transfers. */

#include "triada_board_internal.h"

#include <string.h>

#include <driver/gpio.h>
#include <driver/spi_master.h>
#include <esp_log.h>
#include <esp_rom_sys.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

static const char* TAG = "TriadaBoardSPI";

#define PIN_SCK 12
#define PIN_MOSI 11
#define PIN_MISO 13
#define PIN_CC1101_CSN 2
#define PIN_NRF24_CSN 10
#define PIN_NRF24_CE 3

#define DEV_SPI_FREQ_HZ (4 * 1000 * 1000) /* proven stable for CC1101 + E01 on this carrier */
#define SPI_SCRATCH_LEN 260

static SemaphoreHandle_t s_mutex;
static TaskHandle_t s_owner;
static int s_owner_depth;
static spi_device_handle_t s_cc1101;
static spi_device_handle_t s_nrf24;
static bool s_ready;

/* Static internal RAM scratch: always DMA-capable and 4-byte aligned. */
static uint8_t s_tx_buf[SPI_SCRATCH_LEN] __attribute__((aligned(4)));
static uint8_t s_rx_buf[SPI_SCRATCH_LEN] __attribute__((aligned(4)));

bool board_spi_init(void) {
    if(s_ready) return true;

    if(!s_mutex) s_mutex = xSemaphoreCreateMutex();
    if(!s_mutex) return false;

    spi_bus_config_t bus = {
        .mosi_io_num = PIN_MOSI,
        .miso_io_num = PIN_MISO,
        .sclk_io_num = PIN_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096, /* SDSPI sector transfers share this bus */
    };
    esp_err_t err = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    if(err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(err));
        return false;
    }

    spi_device_interface_config_t dev_cfg = {
        .mode = 0,
        .clock_speed_hz = DEV_SPI_FREQ_HZ,
        .spics_io_num = PIN_CC1101_CSN,
        .queue_size = 1,
    };
    err = spi_bus_add_device(SPI2_HOST, &dev_cfg, &s_cc1101);
    if(err != ESP_OK) {
        ESP_LOGE(TAG, "add CC1101 device failed: %s", esp_err_to_name(err));
        return false;
    }

    dev_cfg.spics_io_num = PIN_NRF24_CSN;
    err = spi_bus_add_device(SPI2_HOST, &dev_cfg, &s_nrf24);
    if(err != ESP_OK) {
        ESP_LOGE(TAG, "add nRF24 device failed: %s", esp_err_to_name(err));
        return false;
    }

    /* nRF24 CE pin */
    gpio_config_t ce_cfg = {
        .pin_bit_mask = 1ULL << PIN_NRF24_CE,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&ce_cfg);
    gpio_set_level((gpio_num_t)PIN_NRF24_CE, 0);

    /* GDO0 is an input for the Sub-GHz backend; keep it pulled down while idle. */
    gpio_config_t gdo0_cfg = {
        .pin_bit_mask = 1ULL << 21,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&gdo0_cfg);

    s_ready = true;
    ESP_LOGI(TAG, "SPI2 ready (SCK=%d MOSI=%d MISO=%d, %d Hz)", PIN_SCK, PIN_MOSI, PIN_MISO,
             DEV_SPI_FREQ_HZ);
    return true;
}

void board_spi_lock_impl(void) {
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    if(s_mutex && s_owner == me) {
        s_owner_depth++;
        return;
    }
    if(s_mutex) xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_owner = me;
    s_owner_depth = 1;
}

void board_spi_unlock_impl(void) {
    if(s_owner != xTaskGetCurrentTaskHandle()) return;
    s_owner_depth--;
    if(s_owner_depth <= 0) {
        s_owner_depth = 0;
        s_owner = NULL;
        if(s_mutex) xSemaphoreGive(s_mutex);
    }
}

static bool spi_txrx_dev(spi_device_handle_t dev, const uint8_t* tx, uint8_t* rx, size_t len) {
    if(!dev || !tx || len == 0 || len > SPI_SCRATCH_LEN) return false;
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    bool took_lock = false;
    if(s_owner != me) {
        board_spi_lock_impl();
        took_lock = true;
    }

    memcpy(s_tx_buf, tx, len);
    memset(s_rx_buf, 0, len);
    spi_transaction_t t = {
        .length = len * 8,
        .tx_buffer = s_tx_buf,
        .rx_buffer = s_rx_buf,
    };
    esp_err_t err = spi_device_polling_transmit(dev, &t);
    if(rx && err == ESP_OK) memcpy(rx, s_rx_buf, len);

    if(took_lock) board_spi_unlock_impl();
    return err == ESP_OK;
}

bool triada_board_nrf24_spi_txrx(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len) {
    (void)ctx;
    return spi_txrx_dev(s_nrf24, tx, rx, len);
}

void triada_board_nrf24_ce(void* ctx, bool level) {
    (void)ctx;
    gpio_set_level((gpio_num_t)PIN_NRF24_CE, level ? 1 : 0);
}

bool triada_board_cc1101_spi_txrx(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len) {
    (void)ctx;
    return spi_txrx_dev(s_cc1101, tx, rx, len);
}

void triada_board_delay_us(void* ctx, uint32_t us) {
    (void)ctx;
    if(us == 0) return;
    /* Radio timing delays must never yield: CC1101/nRF24 sequences run with the
     * shared SPI bus lock held and expect the exact inter-register timing
     * (Momentum's HAL uses esp_rom_delay_us for the same waits). Yielding inside
     * a sequence (e.g. the 5 ms Tpd2stby of the nRF24 jammer bring-up) lets
     * other work run between register writes and can reset the PA/radio. */
    esp_rom_delay_us(us);
}

void triada_board_spi_lock(void) {
    board_spi_lock_impl();
}

void triada_board_spi_unlock(void) {
    board_spi_unlock_impl();
}

/* CC1101 VERSION status register (0x31, burst bit set for status reads). */
uint8_t board_spi_probe_cc1101(void) {
    if(!s_ready) return 0x00;
    const uint8_t tx[2] = {0xF1, 0x00};
    uint8_t rx[2] = {0, 0};
    if(!spi_txrx_dev(s_cc1101, tx, rx, sizeof(tx))) return 0x00;
    return rx[1];
}

/* nRF24 CONFIG register (R_REGISTER | 0x00): low bits 0x08..0x0B after reset. */
uint8_t board_spi_probe_nrf24(void) {
    if(!s_ready) return 0xFF;
    const uint8_t tx[2] = {0x00, 0x00};
    uint8_t rx[2] = {0, 0};
    if(!spi_txrx_dev(s_nrf24, tx, rx, sizeof(tx))) return 0xFF;
    return rx[1];
}
