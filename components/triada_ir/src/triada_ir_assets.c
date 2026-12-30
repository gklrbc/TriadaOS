/* Embedded universal remote libraries (ported from Momentum's
 * applications/main/infrared/resources/infrared/assets directory). The files
 * are baked into the firmware image as read-only blobs via
 * target_add_binary_data, so Universal remotes work without copying anything
 * to the SD card. */

#include "triada_ir.h"

#include <string.h>

#define IR_ASSET(name)                                                      \
    extern const char _binary_##name##_start[];                             \
    extern const char _binary_##name##_end[];

IR_ASSET(tv_ir)
IR_ASSET(audio_ir)
IR_ASSET(projectors_ir)
IR_ASSET(leds_ir)
IR_ASSET(fans_ir)
IR_ASSET(ac_ir)
IR_ASSET(bluray_dvd_ir)
IR_ASSET(monitor_ir)
IR_ASSET(digital_sign_ir)

#undef IR_ASSET

typedef struct {
    const char* file;
    const char* start;
    const char* end;
} ir_asset_t;

#define IR_ASSET_ENTRY(file_, name_) {file_, _binary_##name_##_start, _binary_##name_##_end}

static const ir_asset_t k_assets[] = {
    IR_ASSET_ENTRY("tv.ir", tv_ir),
    IR_ASSET_ENTRY("audio.ir", audio_ir),
    IR_ASSET_ENTRY("projectors.ir", projectors_ir),
    IR_ASSET_ENTRY("leds.ir", leds_ir),
    IR_ASSET_ENTRY("fans.ir", fans_ir),
    IR_ASSET_ENTRY("ac.ir", ac_ir),
    IR_ASSET_ENTRY("bluray_dvd.ir", bluray_dvd_ir),
    IR_ASSET_ENTRY("monitor.ir", monitor_ir),
    IR_ASSET_ENTRY("digital_sign.ir", digital_sign_ir),
};

#undef IR_ASSET_ENTRY

bool triada_ir_universal_asset(const char* file, const char** data, size_t* len) {
    if (!file) return false;
    for (size_t i = 0; i < sizeof(k_assets) / sizeof(k_assets[0]); ++i) {
        if (strcmp(k_assets[i].file, file) == 0) {
            if (data) *data = k_assets[i].start;
            if (len) *len = (size_t)(k_assets[i].end - k_assets[i].start);
            return true;
        }
    }
    return false;
}
