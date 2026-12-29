/* triada_sg_worker.c - ports of Momentum's subghz_worker RX pair filter and
 * subghz_threshold_rssi threshold state machine (pure C11). */

#include "triada_sg_worker.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* subghz_worker.c                                                     */
/* ------------------------------------------------------------------ */

void triada_sg_worker_init(triada_sg_worker_t* w) {
    if (w == NULL) {
        return;
    }
    /* Momentum calloc()s the worker: level=false, duration=0. */
    memset(w, 0, sizeof(*w));
    w->filter_duration = TRIADA_SG_WORKER_FILTER_DEFAULT;
}

void triada_sg_worker_set_filter(triada_sg_worker_t* w, uint16_t filter_us) {
    if (w == NULL) {
        return;
    }
    w->filter_duration = filter_us;
}

size_t triada_sg_worker_feed(
    triada_sg_worker_t* w,
    uint8_t level,
    uint32_t duration_us,
    triada_sg_edge_t* out) {
    if (w == NULL) {
        return 0u;
    }
    const uint8_t lvl = (uint8_t)(level & 1u);
    /* subghz_worker_thread_callback():
     *   if(duration < filter_duration || filter_level_duration.level == level)
     *       filter_level_duration.duration += duration;
     *   else if(filter_level_duration.level != level) {
     *       pair_callback(prev.level, prev.duration);
     *       filter_level_duration.duration = duration;
     *       filter_level_duration.level = level;
     *   }
     * A sub-30us spike is folded into the running pulse without changing its
     * level, so a brief dropout inside a HIGH pulse extends the HIGH pulse. */
    if (duration_us < w->filter_duration || w->level == lvl) {
        w->duration += duration_us;
        return 0u;
    }
    if (out != NULL) {
        out->level = w->level;
        out->duration = w->duration;
    }
    w->duration = duration_us;
    w->level = lvl;
    return 1u;
}

/* ------------------------------------------------------------------ */
/* subghz_threshold_rssi.c                                             */
/* ------------------------------------------------------------------ */

void triada_thr_rssi_init(triada_thr_rssi_t* t, float threshold_dbm) {
    if (t == NULL) {
        return;
    }
    t->threshold = threshold_dbm;
    t->low_count = (uint8_t)TRIADA_SG_THR_RSSI_LOW_COUNT;
}

void triada_thr_rssi_set(triada_thr_rssi_t* t, float threshold_dbm) {
    if (t == NULL) {
        return;
    }
    t->threshold = threshold_dbm;
}

float triada_thr_rssi_get(const triada_thr_rssi_t* t) {
    return t ? t->threshold : TRIADA_SG_RAW_THRESHOLD_MIN;
}

bool triada_thr_rssi_update(triada_thr_rssi_t* t, float rssi_dbm) {
    if (t == NULL) {
        return true;
    }
    /* float_is_equal(threshold, SUBGHZ_RAW_THRESHOLD_MIN): "-" = no gating. */
    if (!(t->threshold > TRIADA_SG_RAW_THRESHOLD_MIN)) {
        return true;
    }
    if (rssi_dbm < t->threshold) {
        if (t->low_count < (uint8_t)TRIADA_SG_THR_RSSI_LOW_COUNT) {
            t->low_count++;
        }
    } else {
        t->low_count = 0u;
    }
    return t->low_count != (uint8_t)TRIADA_SG_THR_RSSI_LOW_COUNT;
}
