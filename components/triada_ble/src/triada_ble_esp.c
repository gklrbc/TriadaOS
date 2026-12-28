/*
 * triada_ble_esp.c - NimBLE backend for the triada_ble component
 * (ESP-IDF 5.4, built-in NimBLE host via the "bt" component).
 *
 * Host bring-up:
 *   nimble_port_init()  (IDF 5.x: inits controller + HCI + host;
 *                        no separate esp_nimble_hci_init() call needed)
 *   -> ble_hs_cfg.sync_cb / reset_cb
 *   -> nimble_port_freertos_init(host_task)
 *   -> wait until the sync callback fires (ble_hs_util_ensure_addr).
 *
 * Scan:
 *   ble_gap_disc() active scan (sends SCAN_REQ so scan responses with
 *   names are collected), 100 ms interval / 100 ms window, devices
 *   deduplicated by (address, address type).
 *
 * Spam:
 *   Non-connectable undirected advertising (BLE_GAP_CONN_MODE_NON,
 *   BLE_HS_FOREVER) from a dedicated FreeRTOS task; payload and random
 *   static advertiser address (ble_hs_id_set_rnd) rotate every
 *   interval_ms. Pattern proven by the Momentum ble_spam HAL.
 *
 * Concurrency: public API calls serialize on s_api_mutex and are not
 * reentrant within one task; the NimBLE host task feeds scan results
 * through a short portMUX-protected list.
 */

#include "triada_ble.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_bt.h"
#include "esp_log.h"
#include "esp_random.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char TAG[] = "triada_ble";

/* Spam advertising interval: 0x20 units of 0.625 ms = 20 ms. */
#define SPAM_ADV_ITVL_UNITS 0x20
/* Scan timing: 100 ms interval / 100 ms window (0.625 ms units). */
#define SCAN_ITVL_UNITS     160
#define SCAN_WINDOW_UNITS   160
/* Host sync wait: 100 x 50 ms. */
#define SYNC_POLL_LOOPS     100
#define SYNC_POLL_SLICE_MS  50
/* Extra time beyond duration_ms granted to the DISC_COMPLETE event. */
#define SCAN_FINISH_SLACK_MS 500
/* Poll steps / timeouts. */
#define WAIT_SLICE_MS        10
#define SCAN_CANCEL_TIMEOUT_MS 1000
#define SPAM_STOP_TIMEOUT_MS   2000
/* Spam task geometry. */
#define SPAM_TASK_STACK_BYTES  4096
#define SPAM_TASK_PRIORITY     4
/* Log only the first payloads, then stay quiet. */
#define SPAM_START_LOG_PACKETS 3

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

/* Serializes the public API; created once, never deleted. */
static SemaphoreHandle_t s_api_mutex;

/* Guards one-time creation of the sync primitives. */
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;

/* Protects the scan result list shared with the NimBLE host task. */
static portMUX_TYPE s_scan_mux = portMUX_INITIALIZER_UNLOCKED;
static struct {
    triada_ble_dev_t* out; /* caller buffer, valid while s_scanning */
    size_t max;
    int count;
} s_scan;
static SemaphoreHandle_t s_scan_done; /* given on DISC_COMPLETE */

static volatile bool s_inited;
static volatile bool s_synced;
static uint8_t s_own_addr_type;

static volatile bool s_scanning;
static volatile bool s_spamming;
static volatile bool s_spam_exit;
static volatile triada_ble_spam_mode_t s_spam_mode;
static volatile uint32_t s_spam_interval_ms;

/* ------------------------------------------------------------------ */
/* Host callbacks                                                      */
/* ------------------------------------------------------------------ */

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_util_ensure_addr failed, rc=%d", rc);
    }
    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_id_infer_auto failed, rc=%d", rc);
        s_own_addr_type = BLE_OWN_ADDR_PUBLIC;
    }
    s_synced = true;
    ESP_LOGI(TAG, "NimBLE host synced (own addr type %u)", (unsigned)s_own_addr_type);
}

static void on_reset(int reason)
{
    s_synced = false;
    ESP_LOGE(TAG, "NimBLE host reset, rc=%d", reason);
}

static void host_task(void* param)
{
    (void)param;
    /* Blocks until nimble_port_stop() from triada_ble_deinit(). */
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ------------------------------------------------------------------ */
/* Scan result handling (runs in the NimBLE host task)                 */
/* ------------------------------------------------------------------ */

static void handle_disc(const struct ble_gap_disc_desc* desc)
{
    char name[TRIADA_BLE_NAME_CAP];
    size_t name_len = triada_ble_core_parse_name(desc->data,
                                                 (size_t)desc->length_data,
                                                 name, sizeof(name));

    portENTER_CRITICAL(&s_scan_mux);
    for (int i = 0; i < s_scan.count; i++) {
        triada_ble_dev_t* d = &s_scan.out[i];
        if (d->addr_type != desc->addr.type) {
            continue;
        }
        if (memcmp(d->addr, desc->addr.val, 6) != 0) {
            continue;
        }
        /* Known device: refresh RSSI, upgrade the name when we finally
         * got one (e.g. complete name in the scan response). */
        d->rssi = desc->rssi;
        if (name_len > 0) {
            size_t old_len = strlen(d->name);
            if (old_len == 0 || name_len > old_len) {
                memcpy(d->name, name, name_len + 1);
            }
        }
        portEXIT_CRITICAL(&s_scan_mux);
        return;
    }
    if ((size_t)s_scan.count < s_scan.max) {
        triada_ble_dev_t* d = &s_scan.out[s_scan.count++];
        memset(d, 0, sizeof(*d));
        if (name_len > 0) {
            memcpy(d->name, name, name_len + 1);
        }
        memcpy(d->addr, desc->addr.val, 6);
        d->rssi = desc->rssi;
        d->addr_type = desc->addr.type;
    }
    portEXIT_CRITICAL(&s_scan_mux);
}

static int gap_event_cb(struct ble_gap_event* event, void* arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_DISC:
        handle_disc(&event->disc);
        break;
    case BLE_GAP_EVENT_DISC_COMPLETE:
        xSemaphoreGive(s_scan_done);
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        /* BLE_HS_FOREVER: only expected after an explicit stop. */
        break;
    default:
        break;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Spam task                                                           */
/* ------------------------------------------------------------------ */

static void spam_task(void* arg)
{
    (void)arg;
    uint8_t payload[TRIADA_BLE_ADV_MAX_LEN];
    uint8_t addr[6];
    char addr_str[18];
    struct ble_gap_adv_params adv;
    unsigned sent = 0;

    /* Non-connectable undirected advertising on all three channels. */
    memset(&adv, 0, sizeof(adv));
    adv.conn_mode = BLE_GAP_CONN_MODE_NON;
    adv.disc_mode = BLE_GAP_DISC_MODE_NON;
    adv.itvl_min = SPAM_ADV_ITVL_UNITS;
    adv.itvl_max = SPAM_ADV_ITVL_UNITS;
    adv.channel_map = BLE_GAP_ADV_DFLT_CHANNEL_MAP;

    ESP_LOGI(TAG, "spam task running (mode=%s interval=%lu ms)",
             triada_ble_spam_mode_name(s_spam_mode),
             (unsigned long)s_spam_interval_ms);

    while (!s_spam_exit) {
        /* Fresh payload + fresh random static address every rotation.
         * Phones dedupe popups by source address, so without rotating
         * the address each popup would only ever appear once. */
        size_t len = triada_ble_core_build_adv(s_spam_mode, payload,
                                               sizeof(payload), addr);

        if (len == 0) {
            /* Cannot happen with validated modes; pace the loop anyway. */
            ESP_LOGE(TAG, "payload build failed for mode %d", (int)s_spam_mode);
            vTaskDelay(pdMS_TO_TICKS(WAIT_SLICE_MS));
            continue;
        }

        ble_gap_adv_stop(); /* stop the previous rotation, ignore rc */

        int rc = ble_hs_id_set_rnd(addr);
        if (rc != 0) {
            ESP_LOGW(TAG, "ble_hs_id_set_rnd failed, rc=%d", rc);
        }
        rc = ble_gap_adv_set_data(payload, (int)len);
        if (rc != 0) {
            ESP_LOGE(TAG, "ble_gap_adv_set_data failed, rc=%d", rc);
        } else {
            rc = ble_gap_adv_start(BLE_OWN_ADDR_RANDOM, NULL, BLE_HS_FOREVER,
                                   &adv, gap_event_cb, NULL);
            if (rc != 0) {
                ESP_LOGE(TAG, "ble_gap_adv_start failed, rc=%d", rc);
            }
        }

        if (sent < SPAM_START_LOG_PACKETS) {
            if (triada_ble_core_format_addr(addr, addr_str, sizeof(addr_str))) {
                ESP_LOGI(TAG, "spam #%u: mode=%s label=%s len=%u addr=%s",
                         sent + 1u, triada_ble_spam_mode_name(s_spam_mode),
                         triada_ble_core_last_label(), (unsigned)len, addr_str);
            }
        } else if (sent == SPAM_START_LOG_PACKETS) {
            ESP_LOGI(TAG, "spam running, further packets not logged");
        }
        sent++;

        vTaskDelay(pdMS_TO_TICKS(s_spam_interval_ms));
    }

    ble_gap_adv_stop();
    s_spamming = false;
    ESP_LOGI(TAG, "spam task exited after %u payload(s)", sent);
    vTaskDelete(NULL);
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

static void set_max_tx_power(void)
{
#ifdef ESP_PWR_LVL_P21
    esp_err_t err = esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, ESP_PWR_LVL_P21);
    if (err == ESP_OK) {
        err = esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT, ESP_PWR_LVL_P21);
    }
#else
    esp_err_t err = esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, ESP_PWR_LVL_P20);
    if (err == ESP_OK) {
        err = esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT, ESP_PWR_LVL_P20);
    }
#endif
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_ble_tx_power_set failed: %d", (int)err);
    }
}

bool triada_ble_init(void)
{
    if (s_inited && s_synced) {
        return true;
    }
    portENTER_CRITICAL(&s_init_mux);
    if (s_api_mutex == NULL) {
        s_api_mutex = xSemaphoreCreateMutex();
        s_scan_done = xSemaphoreCreateBinary();
    }
    portEXIT_CRITICAL(&s_init_mux);
    if (s_api_mutex == NULL || s_scan_done == NULL) {
        ESP_LOGE(TAG, "failed to allocate sync primitives");
        return false;
    }

    xSemaphoreTake(s_api_mutex, portMAX_DELAY);
    if (!s_inited) {
        /* IDF 5.x: nimble_port_init() initializes the controller, HCI and
         * the host; esp_nimble_hci_init() is called internally. */
        esp_err_t err = nimble_port_init();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "nimble_port_init failed: %d", (int)err);
            xSemaphoreGive(s_api_mutex);
            return false;
        }

        ble_svc_gap_init();
        ble_svc_gatt_init();

        triada_ble_core_seed(esp_random());
        ble_hs_cfg.sync_cb = on_sync;
        ble_hs_cfg.reset_cb = on_reset;

        set_max_tx_power();
        nimble_port_freertos_init(host_task);
        s_inited = true;
    }
    xSemaphoreGive(s_api_mutex);

    for (int i = 0; i < SYNC_POLL_LOOPS && !s_synced; i++) {
        vTaskDelay(pdMS_TO_TICKS(SYNC_POLL_SLICE_MS));
    }
    if (!s_synced) {
        ESP_LOGE(TAG, "NimBLE host sync timeout");
        return false;
    }
    return true;
}

void triada_ble_deinit(void)
{
    if (!s_inited) {
        return;
    }

    triada_ble_spam_stop();

    xSemaphoreTake(s_api_mutex, portMAX_DELAY);
    if (s_scanning) {
        ble_gap_disc_cancel();
        for (int i = 0; i < SCAN_CANCEL_TIMEOUT_MS / WAIT_SLICE_MS && s_scanning; i++) {
            vTaskDelay(pdMS_TO_TICKS(WAIT_SLICE_MS));
        }
    }
    int rc = nimble_port_stop();
    if (rc == 0) {
        nimble_port_deinit();
    } else {
        ESP_LOGW(TAG, "nimble_port_stop failed, rc=%d", rc);
    }
    s_synced = false;
    s_inited = false;
    xSemaphoreGive(s_api_mutex);
    ESP_LOGI(TAG, "NimBLE host deinitialized");
}

bool triada_ble_is_ready(void)
{
    return s_inited && s_synced;
}

bool triada_ble_is_scanning(void)
{
    return s_scanning;
}

bool triada_ble_is_spamming(void)
{
    return s_spamming;
}

int triada_ble_scan(triada_ble_dev_t* out, size_t max, uint32_t duration_ms)
{
    struct ble_gap_disc_params disc;
    uint32_t waited = 0;
    bool finished = false;
    int count;

    if (out == NULL || max == 0) {
        ESP_LOGE(TAG, "scan: invalid arguments");
        return -1;
    }
    if (duration_ms == 0) {
        duration_ms = TRIADA_BLE_SCAN_DEFAULT_DURATION_MS;
    }
    if (duration_ms > TRIADA_BLE_SCAN_MAX_DURATION_MS) {
        duration_ms = TRIADA_BLE_SCAN_MAX_DURATION_MS;
    }
    if (!triada_ble_init()) {
        return -1;
    }

    xSemaphoreTake(s_api_mutex, portMAX_DELAY);

    if (s_spamming) {
        ESP_LOGE(TAG, "scan refused: BLE spam is active, stop it first");
        xSemaphoreGive(s_api_mutex);
        return -1;
    }
    if (s_scanning) {
        ESP_LOGE(TAG, "scan refused: another scan is in progress");
        xSemaphoreGive(s_api_mutex);
        return -1;
    }

    s_scan.out = out;
    s_scan.max = max;
    s_scan.count = 0;
    s_scanning = true;

    /* Drain a possible stale completion token from a previous scan. */
    while (xSemaphoreTake(s_scan_done, 0) == pdTRUE) {
    }

    /* Active scan (SCAN_REQ -> scan responses carry the local names),
     * 100 ms interval / 100 ms window, no duplicates filter: sightings
     * refresh RSSI/names and deduplication happens in handle_disc(). */
    memset(&disc, 0, sizeof(disc));
    disc.itvl_min = SCAN_ITVL_UNITS;
    disc.itvl_max = SCAN_ITVL_UNITS;
    disc.window = SCAN_WINDOW_UNITS;
    disc.filter_policy = 0;
    disc.limited = 0;
    disc.passive = 0;
    disc.filter_duplicates = 0;

    int rc = ble_gap_disc(s_own_addr_type, (int32_t)duration_ms, &disc,
                          gap_event_cb, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_disc failed, rc=%d", rc);
        s_scanning = false;
        xSemaphoreGive(s_api_mutex);
        return -1;
    }
    ESP_LOGI(TAG, "scan started (%lu ms)", (unsigned long)duration_ms);

    /* Wait for DISC_COMPLETE; stop early when the buffer is full. */
    while (!finished) {
        if (xSemaphoreTake(s_scan_done, pdMS_TO_TICKS(WAIT_SLICE_MS)) == pdTRUE) {
            finished = true;
            break;
        }
        waited += WAIT_SLICE_MS;
        bool full;
        portENTER_CRITICAL(&s_scan_mux);
        full = ((size_t)s_scan.count >= s_scan.max);
        portEXIT_CRITICAL(&s_scan_mux);
        if (full || waited >= duration_ms + SCAN_FINISH_SLACK_MS) {
            /* Cancelling triggers a DISC_COMPLETE event. */
            ble_gap_disc_cancel();
            if (xSemaphoreTake(s_scan_done, pdMS_TO_TICKS(SCAN_FINISH_SLACK_MS)) == pdTRUE) {
                finished = true;
            } else {
                ESP_LOGW(TAG, "scan cancel not confirmed");
                break;
            }
        }
    }

    portENTER_CRITICAL(&s_scan_mux);
    count = s_scan.count;
    portEXIT_CRITICAL(&s_scan_mux);
    s_scanning = false;
    xSemaphoreGive(s_api_mutex);

    ESP_LOGI(TAG, "scan done: %d device(s)", count);
    return count;
}

bool triada_ble_spam_start(triada_ble_spam_mode_t mode, uint32_t interval_ms)
{
    if ((unsigned)mode >= (unsigned)TRIADA_BLE_SPAM_MODE_COUNT) {
        ESP_LOGE(TAG, "spam_start: invalid mode %d", (int)mode);
        return false;
    }
    if (interval_ms == 0) {
        interval_ms = TRIADA_BLE_SPAM_INTERVAL_DEFAULT_MS;
    }
    if (interval_ms < TRIADA_BLE_SPAM_INTERVAL_MIN_MS) {
        interval_ms = TRIADA_BLE_SPAM_INTERVAL_MIN_MS;
    }
    if (interval_ms > TRIADA_BLE_SPAM_INTERVAL_MAX_MS) {
        interval_ms = TRIADA_BLE_SPAM_INTERVAL_MAX_MS;
    }
    if (!triada_ble_init()) {
        return false;
    }

    xSemaphoreTake(s_api_mutex, portMAX_DELAY);

    /* Advertising and scanning are mutually exclusive on NimBLE:
     * stop an active scan first. */
    for (int i = 0; i < SCAN_CANCEL_TIMEOUT_MS / WAIT_SLICE_MS && s_scanning; i++) {
        ble_gap_disc_cancel();
        vTaskDelay(pdMS_TO_TICKS(WAIT_SLICE_MS));
    }
    if (s_scanning) {
        ESP_LOGE(TAG, "spam_start: scan did not stop");
        xSemaphoreGive(s_api_mutex);
        return false;
    }

    /* Restart semantics: bring a running spam session down first. */
    if (s_spamming) {
        s_spam_exit = true;
        for (int i = 0; i < SPAM_STOP_TIMEOUT_MS / WAIT_SLICE_MS && s_spamming; i++) {
            vTaskDelay(pdMS_TO_TICKS(WAIT_SLICE_MS));
        }
        if (s_spamming) {
            ESP_LOGE(TAG, "spam_start: previous spam task did not stop");
            xSemaphoreGive(s_api_mutex);
            return false;
        }
    }

    s_spam_mode = mode;
    s_spam_interval_ms = interval_ms;
    s_spam_exit = false;
    s_spamming = true;

    /* NULL handle: the task's lifetime is tracked via s_spamming. */
    bool ok = (xTaskCreate(spam_task, "ble_spam", SPAM_TASK_STACK_BYTES, NULL,
                           SPAM_TASK_PRIORITY, NULL) == pdPASS);
    if (!ok) {
        s_spamming = false;
        ESP_LOGE(TAG, "spam_start: failed to create spam task");
    }
    xSemaphoreGive(s_api_mutex);

    if (ok) {
        ESP_LOGI(TAG, "spam started: mode=%s interval=%lu ms",
                 triada_ble_spam_mode_name(mode), (unsigned long)interval_ms);
    }
    return ok;
}

void triada_ble_spam_stop(void)
{
    if (s_api_mutex == NULL) {
        return;
    }
    xSemaphoreTake(s_api_mutex, portMAX_DELAY);
    if (!s_spamming) {
        xSemaphoreGive(s_api_mutex);
        return;
    }
    s_spam_exit = true;
    int waited = 0;
    while (s_spamming && waited < SPAM_STOP_TIMEOUT_MS) {
        vTaskDelay(pdMS_TO_TICKS(WAIT_SLICE_MS));
        waited += WAIT_SLICE_MS;
    }
    if (s_spamming) {
        ESP_LOGE(TAG, "spam task did not stop within %d ms", SPAM_STOP_TIMEOUT_MS);
    } else {
        ESP_LOGI(TAG, "spam stopped");
    }
    xSemaphoreGive(s_api_mutex);
}
