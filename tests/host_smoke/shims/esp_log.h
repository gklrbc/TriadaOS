#pragma once
/* Minimal esp_log.h shim for the host smoke test. */
#define ESP_LOGE(tag, fmt, ...) ((void)(tag), (void)0)
#define ESP_LOGW(tag, fmt, ...) ((void)(tag), (void)0)
#define ESP_LOGI(tag, fmt, ...) ((void)(tag), (void)0)
#define ESP_LOGD(tag, fmt, ...) ((void)(tag), (void)0)
