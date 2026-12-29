/* triada_rawrec.c - Momentum Read RAW recorder + view model (pure C11).
 *
 * Reference (read-only): momentum-triada lib/subghz/protocols/raw.c
 *   subghz_protocol_raw_save_to_file_init / _write / _stop / _pause,
 *   subghz_protocol_decoder_raw_feed, subghz_protocol_raw_get_sample_write,
 * and applications/main/subghz/views/subghz_read_raw.c
 *   subghz_read_raw_add_data_rssi. */

#include "triada_rawrec.h"

#include <string.h>

void triada_rawrec_init(triada_rawrec_t* rr) {
    if (rr == NULL) {
        return;
    }
    memset(rr, 0, sizeof(*rr));
}

bool triada_rawrec_open(triada_rawrec_t* rr, triada_rawrec_block_fn cb, void* ctx) {
    if (rr == NULL) {
        return false;
    }
    rr->ind = 0u;
    rr->sample_write = 0u;
    rr->last_level = 0u; /* raw.c: last_level = false */
    rr->paused = false;
    rr->open = true;
    rr->write_cb = cb;
    rr->write_ctx = ctx;
    return true;
}

static void rr_flush_block(triada_rawrec_t* rr) {
    if (rr->ind == 0u) {
        return;
    }
    if (rr->write_cb != NULL) {
        rr->write_cb(rr->write_ctx, rr->block, (size_t)rr->ind);
    }
    rr->sample_write += (uint32_t)rr->ind;
    rr->ind = 0u;
}

void triada_rawrec_feed(triada_rawrec_t* rr, uint8_t level, uint32_t duration_us) {
    if (rr == NULL) {
        return;
    }
    /* raw.c subghz_protocol_decoder_raw_feed():
     *   if((!pause && (upload_raw != NULL)) && (duration < 1000000)) {
     *       if(duration > te_short 50) {
     *           if(last_level != level) {
     *               last_level = level;
     *               upload_raw[ind_write++] = level ? duration : -duration;
     *           }
     *       }
     *       if(ind_write == 512) save_to_file_write();
     *   } */
    if (rr->paused || !rr->open || duration_us >= TRIADA_RAWREC_MAX_DURATION_US) {
        return;
    }
    const uint8_t lvl = (uint8_t)(level & 1u);
    if (duration_us > TRIADA_RAWREC_TE_SHORT) {
        if (rr->last_level != lvl) {
            rr->last_level = lvl;
            rr->block[rr->ind++] =
                lvl ? (int32_t)duration_us : -(int32_t)duration_us;
        }
    }
    if (rr->ind >= (uint16_t)TRIADA_RAWREC_BLOCK) {
        rr_flush_block(rr);
    }
}

void triada_rawrec_pause(triada_rawrec_t* rr, bool pause) {
    if (rr == NULL) {
        return;
    }
    if (rr->paused != pause) {
        rr->paused = pause;
    }
}

bool triada_rawrec_is_paused(const triada_rawrec_t* rr) {
    return (rr != NULL) && rr->paused;
}

bool triada_rawrec_is_open(const triada_rawrec_t* rr) {
    return (rr != NULL) && rr->open;
}

bool triada_rawrec_close(triada_rawrec_t* rr) {
    if (rr == NULL) {
        return false;
    }
    /* save_to_file_stop(): flush a partial block, close the file. */
    bool flushed = false;
    if (rr->open && rr->ind != 0u) {
        rr_flush_block(rr);
        flushed = true;
    }
    rr->open = false;
    return flushed;
}

size_t triada_rawrec_sample_count(const triada_rawrec_t* rr) {
    if (rr == NULL) {
        return 0u;
    }
    return (size_t)rr->sample_write + (size_t)rr->ind;
}

/* ------------------------------------------------------------------ */
/* View model (subghz_read_raw)                                        */
/* ------------------------------------------------------------------ */

void triada_rawrec_view_reset(triada_rawrec_t* rr) {
    if (rr == NULL) {
        return;
    }
    /* set_status(): ind_write = 0, rssi_history_end = false, "0 spl." */
    rr->rssi_head = 0u;
    rr->rssi_wrapped = false;
    rr->rssi_cur = 0u;
}

uint8_t triada_rawrec_rssi_bar(int8_t dbm) {
    const float rssi = (float)dbm;
    if (rssi < TRIADA_RAWREC_RSSI_MIN_DBM) {
        return 0u;
    }
    const float v = (rssi - TRIADA_RAWREC_RSSI_MIN_DBM) / TRIADA_RAWREC_RSSI_DIVISOR;
    if (v >= 255.0f) {
        return 255u;
    }
    return (uint8_t)v;
}

void triada_rawrec_view_rssi(triada_rawrec_t* rr, int8_t dbm, bool trace) {
    if (rr == NULL) {
        return;
    }
    const uint8_t bar = triada_rawrec_rssi_bar(dbm);
    rr->rssi_cur = bar;
    rr->rssi_dbm = dbm;
    if (trace) {
        rr->rssi_hist[rr->rssi_head++] = bar;
        if (rr->rssi_head >= (uint8_t)TRIADA_RAWREC_RSSI_POINTS) {
            rr->rssi_wrapped = true;
            rr->rssi_head = 0u;
        }
    } else {
        /* subghz_read_raw_add_data_rssi(): trace == false overwrites the
         * slot at ind_write without advancing it. */
        rr->rssi_hist[rr->rssi_head] = bar;
    }
}
