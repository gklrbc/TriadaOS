/* triada_rawrec.h - Momentum Sub-GHz "Read RAW" recording mechanics.
 *
 * Pure C11 port of lib/subghz/protocols/raw.c (RAW decoder file recorder) and
 * the subghz_read_raw view model (RSSI trace ring + sample counter):
 *
 *  - feed(): while the recording is open and not paused, edges with duration
 *    < 1 s and > 50 us are stored (level change only, signed: +HIGH / -LOW)
 *    into a 512-sample block; a full block is flushed through the block
 *    callback (the app appends one Flipper "RAW_Data:" line to RAW_.sub).
 *  - pause(): while paused everything is ignored; close() flushes the
 *    pending partial block.
 *  - sample_count() = samples flushed + samples pending (Momentum
 *    subghz_protocol_raw_get_sample_write() = sample_write + ind_write).
 *  - The view trace keeps 100 bar heights; bars are pushed only while the
 *    threshold state machine reports "above" (trace=true), otherwise the
 *    current slot is overwritten in place (Momentum add_data_rssi). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TRIADA_RAWREC_BLOCK 512u
#define TRIADA_RAWREC_TE_SHORT 50u
#define TRIADA_RAWREC_MAX_DURATION_US 1000000u
#define TRIADA_RAWREC_RSSI_POINTS 100u
#define TRIADA_RAWREC_RSSI_MIN_DBM (-90.0f)
#define TRIADA_RAWREC_RSSI_DIVISOR 2.7f

typedef void (*triada_rawrec_block_fn)(void* ctx, const int32_t* samples, size_t count);

typedef struct {
    /* recorder state */
    int32_t block[TRIADA_RAWREC_BLOCK]; /* pending RAW_Data samples (signed us) */
    uint16_t ind;                       /* samples pending in block (ind_write) */
    uint32_t sample_write;              /* samples already flushed to the file */
    bool open;                          /* recording session active (file open) */
    bool paused;                        /* RSSI threshold pause (save_to_file_pause) */
    uint8_t last_level;                 /* raw.c decoder last_level (starts false) */
    triada_rawrec_block_fn write_cb;    /* called for each flushed block */
    void* write_ctx;

    /* subghz_read_raw view model */
    uint8_t rssi_hist[TRIADA_RAWREC_RSSI_POINTS]; /* bar heights (0..255) */
    uint8_t rssi_head;                            /* next write slot 0..99 */
    bool rssi_wrapped;                            /* rssi_history_end */
    uint8_t rssi_cur;                             /* current bar height */
    int8_t rssi_dbm;                              /* last RSSI sample */
} triada_rawrec_t;

void triada_rawrec_init(triada_rawrec_t* rr);

/* Start a recording session (RAW file opened by the caller). Resets block
 * state, sample counters, last_level=false, paused=false. */
bool triada_rawrec_open(triada_rawrec_t* rr, triada_rawrec_block_fn cb, void* ctx);

/* Feed one filtered edge (triada_sg_worker output), microseconds. */
void triada_rawrec_feed(triada_rawrec_t* rr, uint8_t level, uint32_t duration_us);

/* Momentum subghz_protocol_raw_save_to_file_pause(): while paused feed()
 * ignores every edge (last_level is not updated). */
void triada_rawrec_pause(triada_rawrec_t* rr, bool pause);
bool triada_rawrec_is_paused(const triada_rawrec_t* rr);
bool triada_rawrec_is_open(const triada_rawrec_t* rr);

/* Flush the pending partial block (if any) and close the recording session.
 * Returns true when a block was flushed by this call. */
bool triada_rawrec_close(triada_rawrec_t* rr);

/* sample_write + ind (Momentum get_sample_write()). */
size_t triada_rawrec_sample_count(const triada_rawrec_t* rr);

/* ---- view model ------------------------------------------------------ */

/* set_status(Start): clear the trace cursor and the sample display. */
void triada_rawrec_view_reset(triada_rawrec_t* rr);

/* Momentum bar height: 0 below -90 dBm, else (dbm - (-90)) / 2.7. */
uint8_t triada_rawrec_rssi_bar(int8_t dbm);

/* Momentum subghz_read_raw_add_data_rssi(): trace=true pushes the bar into
 * the ring (advancing the cursor, wrapping at 100); trace=false overwrites
 * the current slot without advancing. */
void triada_rawrec_view_rssi(triada_rawrec_t* rr, int8_t dbm, bool trace);

#ifdef __cplusplus
}
#endif
