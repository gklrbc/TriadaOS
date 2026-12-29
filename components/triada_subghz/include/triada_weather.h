/* triada_weather.h - Flipper/Momentum "Weather Station" protocol decoders,
 * ported to pure C11 for TriadaOS (no ESP-IDF / Flipper dependencies).
 *
 * Decode one OOK pulse burst with every supported weather-sensor protocol.
 * Timing constants, tolerances, bit packing, Manchester handling and checksum
 * gating follow the reference Flipper Zero decoders
 * (applications_user/weather_station/protocols (C sources)) so captures recorded on
 * real hardware decode identically. */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char protocol[24];  /* protocol name as in Flipper (e.g. "Oregon2", "Acurite 592TXR") */
    uint64_t data;      /* raw decoded bit frame (if available) */
    uint8_t bits;       /* decoded bit count */
    bool has_id;
    uint32_t id;
    bool has_channel;
    uint8_t channel;    /* as decoded; app formats */
    bool has_battery_low;
    bool battery_low;
    bool has_temp;
    float temp_c;
    bool has_humidity;
    uint8_t humidity_pct;
    bool has_btn;
    uint8_t btn;
} triada_weather_reading_t;

typedef void (*triada_weather_cb_t)(const triada_weather_reading_t* reading, void* ctx);

/* Decode one captured OOK burst. durations_us[] are alternating level durations
 * in microseconds; durations_us[0] has level first_level (0 = low / carrier off,
 * 1 = high), each next element toggles the level. Runs every protocol decoder
 * over the capture (fresh state each call), invokes cb for each decoded frame
 * and returns the number of readings reported. */
size_t triada_weather_decode(const uint16_t* durations_us, size_t count, uint8_t first_level,
                             triada_weather_cb_t cb, void* ctx);

/* Introspection for tests/UI. */
size_t triada_weather_protocol_count(void);
const char* triada_weather_protocol_name(size_t index);

#ifdef __cplusplus
}
#endif
