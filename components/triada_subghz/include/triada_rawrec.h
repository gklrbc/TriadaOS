#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define TRIADA_RAWREC_MAX_SAMPLES 4096
#define TRIADA_RAWREC_RSSI_POINTS 100

typedef struct {
    uint16_t samples[TRIADA_RAWREC_MAX_SAMPLES]; /* captured durations, us */
    size_t count;             /* samples currently in samples[] */
    bool full;                /* buffer reached MAX_SAMPLES */
    bool recording;           /* append() accepts samples only while true */
    bool saved;               /* no unsaved samples (true after reset/init/mark_saved) */
    uint32_t freq_hz;         /* frequency of the recording */
    uint8_t preset;           /* triada_subghz_preset_t value */
    /* RSSI trace (Momentum subghz_read_raw view semantics): 0..100 bar heights */
    uint8_t rssi_hist[TRIADA_RAWREC_RSSI_POINTS];
    uint8_t rssi_head;        /* next write slot (0..99) */
    bool rssi_wrapped;        /* ring has wrapped at least once */
    uint8_t rssi_cur;         /* current bar height 0..100 */
    int8_t rssi_dbm;          /* last RSSI in dBm */
    int8_t threshold_dbm;     /* threshold, e.g. -85 */
} triada_rawrec_t;

void triada_rawrec_init(triada_rawrec_t* rr, uint32_t freq_hz, uint8_t preset, int8_t threshold_dbm);
void triada_rawrec_reset(triada_rawrec_t* rr);     /* clear samples+rssi trace, count=0, full=false, recording=false, saved=true; keep freq/preset/threshold */
void triada_rawrec_start(triada_rawrec_t* rr);     /* recording=true (does not clear existing samples; caller resets first) */
void triada_rawrec_stop(triada_rawrec_t* rr);      /* recording=false (samples kept) */
bool triada_rawrec_append(triada_rawrec_t* rr, const uint16_t* durations_us, size_t n);
   /* only while recording && !full: copy durations (stop at MAX), count+=, full=(count==MAX);
      when anything appended: saved=false; if buffer becomes full set recording=false; returns true if any sample appended */
bool triada_rawrec_is_full(const triada_rawrec_t* rr);
void triada_rawrec_mark_saved(triada_rawrec_t* rr); /* saved=true */
void triada_rawrec_set_threshold(triada_rawrec_t* rr, int8_t threshold_dbm);

/* RSSI trace update (called periodically, e.g. every 40-50 ms):
 * rssi_cur = triada_rawrec_rssi_bar(dbm); rssi_dbm = dbm.
 * If dbm >= threshold_dbm (signal "above"): write rssi_cur into rssi_hist[rssi_head],
 *   advance rssi_head=(rssi_head+1)%POINTS, set rssi_wrapped when head wraps to 0 (Momentum trace=true).
 * Else: write rssi_cur into rssi_hist[rssi_head] WITHOUT advancing (overwrite current slot; trace=false). */
void triada_rawrec_rssi(triada_rawrec_t* rr, int8_t dbm);
bool triada_rawrec_rssi_above(const triada_rawrec_t* rr); /* last dbm >= threshold_dbm */

/* Bar height 0..100 for a dBm value: linear from -105 dBm (0) to -35 dBm (100), clamped. */
uint8_t triada_rawrec_rssi_bar(int8_t dbm);

#ifdef __cplusplus
}
#endif
