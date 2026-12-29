/* triada_rawrec - Sub-GHz "Read RAW" recorder model for TriadaOS.
 *
 * Pure data/state port of the Flipper/Momentum SubGhz Read RAW view
 * mechanics: a bounded duration-sample buffer with a saved flag, plus an
 * RSSI trace ring (100 bar heights) that only scrolls while the signal is
 * at or above the detection threshold. The UI reads the struct and draws
 * it; nothing here touches a radio, a timer or a display.
 */

#include "triada_rawrec.h"

#include <string.h>

/* RSSI bar calibration: linear from -105 dBm (0) to -35 dBm (100). */
#define RAWREC_RSSI_MIN_DBM (-105)
#define RAWREC_RSSI_MAX_DBM (-35)
#define RAWREC_RSSI_SPAN_DBM (RAWREC_RSSI_MAX_DBM - RAWREC_RSSI_MIN_DBM)
/* Value reported before the first rssi() call (always below any threshold,
 * so rssi_above() reads false on a fresh recorder). */
#define RAWREC_IDLE_DBM RAWREC_RSSI_MIN_DBM

void triada_rawrec_init(triada_rawrec_t* rr, uint32_t freq_hz, uint8_t preset, int8_t threshold_dbm)
{
    if (rr == NULL) {
        return;
    }
    memset(rr->samples, 0, sizeof(rr->samples));
    memset(rr->rssi_hist, 0, sizeof(rr->rssi_hist));
    rr->count = 0;
    rr->full = false;
    rr->recording = false;
    rr->saved = true;
    rr->freq_hz = freq_hz;
    rr->preset = preset;
    rr->rssi_head = 0;
    rr->rssi_wrapped = false;
    rr->rssi_cur = 0;
    rr->rssi_dbm = RAWREC_IDLE_DBM;
    rr->threshold_dbm = threshold_dbm;
}

void triada_rawrec_reset(triada_rawrec_t* rr)
{
    if (rr == NULL) {
        return;
    }
    memset(rr->samples, 0, sizeof(rr->samples));
    memset(rr->rssi_hist, 0, sizeof(rr->rssi_hist));
    rr->count = 0;
    rr->full = false;
    rr->recording = false;
    rr->saved = true;
    rr->rssi_head = 0;
    rr->rssi_wrapped = false;
    rr->rssi_cur = 0;
    rr->rssi_dbm = RAWREC_IDLE_DBM;
    /* freq_hz, preset and threshold_dbm are intentionally kept. */
}

void triada_rawrec_start(triada_rawrec_t* rr)
{
    if (rr == NULL) {
        return;
    }
    rr->recording = true;
}

void triada_rawrec_stop(triada_rawrec_t* rr)
{
    if (rr == NULL) {
        return;
    }
    rr->recording = false;
}

bool triada_rawrec_append(triada_rawrec_t* rr, const uint16_t* durations_us, size_t n)
{
    size_t room;
    size_t take;

    if (rr == NULL || durations_us == NULL || n == 0) {
        return false;
    }
    if (!rr->recording || rr->full) {
        return false;
    }

    room = (size_t)TRIADA_RAWREC_MAX_SAMPLES - rr->count;
    take = (n < room) ? n : room;
    memcpy(&rr->samples[rr->count], durations_us, take * sizeof(uint16_t));
    rr->count += take;
    rr->saved = false;
    if (rr->count >= (size_t)TRIADA_RAWREC_MAX_SAMPLES) {
        rr->count = (size_t)TRIADA_RAWREC_MAX_SAMPLES;
        rr->full = true;
        rr->recording = false;
    }
    return true;
}

bool triada_rawrec_is_full(const triada_rawrec_t* rr)
{
    return (rr != NULL) && rr->full;
}

void triada_rawrec_mark_saved(triada_rawrec_t* rr)
{
    if (rr == NULL) {
        return;
    }
    rr->saved = true;
}

void triada_rawrec_set_threshold(triada_rawrec_t* rr, int8_t threshold_dbm)
{
    if (rr == NULL) {
        return;
    }
    rr->threshold_dbm = threshold_dbm;
}

uint8_t triada_rawrec_rssi_bar(int8_t dbm)
{
    int v = (int)dbm - RAWREC_RSSI_MIN_DBM; /* 0 at -105 dBm, 70 at -35 dBm */

    if (v <= 0) {
        return 0;
    }
    if (v >= RAWREC_RSSI_SPAN_DBM) {
        return 100;
    }
    return (uint8_t)((v * 100) / RAWREC_RSSI_SPAN_DBM);
}

void triada_rawrec_rssi(triada_rawrec_t* rr, int8_t dbm)
{
    if (rr == NULL) {
        return;
    }
    rr->rssi_cur = triada_rawrec_rssi_bar(dbm);
    rr->rssi_dbm = dbm;
    if (dbm >= rr->threshold_dbm) {
        /* Signal above threshold: append the bar and scroll the trace. */
        rr->rssi_hist[rr->rssi_head] = rr->rssi_cur;
        rr->rssi_head = (uint8_t)((rr->rssi_head + 1u) % (unsigned)TRIADA_RAWREC_RSSI_POINTS);
        if (rr->rssi_head == 0) {
            rr->rssi_wrapped = true;
        }
    } else {
        /* Below threshold: hold the trace (overwrite current slot in place). */
        rr->rssi_hist[rr->rssi_head] = rr->rssi_cur;
    }
}

bool triada_rawrec_rssi_above(const triada_rawrec_t* rr)
{
    return (rr != NULL) && (rr->rssi_dbm >= rr->threshold_dbm);
}
