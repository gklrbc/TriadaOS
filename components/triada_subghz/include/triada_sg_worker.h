/* triada_sg_worker.h - Momentum Sub-GHz RX mechanics shared by Read and
 * Read RAW: the subghz_worker edge filter and the subghz_threshold_rssi
 * signal-above-threshold state machine (pure C11, host-testable). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- subghz_worker.c filter ---------------------------------------------
 * The CC1101 async RX delivers raw (level, duration) pairs. Momentum's worker
 * merges consecutive same-level durations and folds pulses shorter than
 * filter_duration (30 us) into the current level (duration added, level kept),
 * emitting strictly alternating (level, duration) pairs to the decoders. */
#define TRIADA_SG_WORKER_FILTER_DEFAULT 30u

typedef struct {
    uint8_t level;             /* accumulated level, 0 = LOW, 1 = HIGH */
    uint32_t duration;         /* accumulated duration, us */
    uint16_t filter_duration;  /* us */
} triada_sg_worker_t;

typedef struct {
    uint8_t level;
    uint32_t duration;
} triada_sg_edge_t;

void triada_sg_worker_init(triada_sg_worker_t* w);
void triada_sg_worker_set_filter(triada_sg_worker_t* w, uint16_t filter_us);

/* Feed one raw run. Returns 1 and fills *out when a filtered edge is emitted
 * (the previous accumulated level), 0 otherwise. out may be NULL. */
size_t triada_sg_worker_feed(
    triada_sg_worker_t* w,
    uint8_t level,
    uint32_t duration_us,
    triada_sg_edge_t* out);

/* ---- subghz_threshold_rssi.c ---------------------------------------------
 * SUBGHZ_RAW_THRESHOLD_MIN (-90.0 dBm, menu value "-----") disables gating:
 * is_above is always true. Otherwise a drop below the threshold has to
 * persist for THR_RSSI_LOW_COUNT (10) ticks before is_above becomes false;
 * one sample at/above the threshold restores is_above immediately. */
#define TRIADA_SG_RAW_THRESHOLD_MIN (-90.0f)
#define TRIADA_SG_THR_RSSI_LOW_COUNT 10u

typedef struct {
    float threshold;   /* dBm */
    uint8_t low_count; /* 0..10, starts at 10 (below until proven above) */
} triada_thr_rssi_t;

void triada_thr_rssi_init(triada_thr_rssi_t* t, float threshold_dbm);
void triada_thr_rssi_set(triada_thr_rssi_t* t, float threshold_dbm);
float triada_thr_rssi_get(const triada_thr_rssi_t* t);

/* Port of subghz_threshold_get_rssi_data(): returns is_above and advances the
 * hysteresis counter. */
bool triada_thr_rssi_update(triada_thr_rssi_t* t, float rssi_dbm);

#ifdef __cplusplus
}
#endif
