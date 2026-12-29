/* triada_proto_static.c - streaming ports of Momentum's static OOK decoders.
 *
 * References (read-only): momentum-triada lib/subghz/protocols/
 *   princeton.c, came.c, nice_flo.c, gate_tx.c, linear.c
 * Every state machine, constant and DURATION_DIFF window is copied exactly;
 * only the callback plumbing is replaced by the fired_mask/frames event. */

#include "triada_proto_static.h"

#include <string.h>

#define STATIC_DD(x, y) (((x) > (y)) ? ((x) - (y)) : ((y) - (x)))

static int32_t static_roundf(float v) {
    return (int32_t)((v >= 0.0f) ? (v + 0.5f) : (v - 0.5f));
}

/* ------------------------------------------------------------------ */
/* Princeton (princeton.c)                                             */
/* ------------------------------------------------------------------ */

#define PR_TE_SHORT 390u
#define PR_TE_LONG 1170u
#define PR_TE_DELTA 300u
#define PR_MIN_BITS 24u
#define PR_GUARD_DEFAULT 30u

enum { PR_RESET = 0, PR_SAVE_DURATION = 1, PR_CHECK_DURATION = 2 };

static bool pr_feed(triada_static_rx_t* r, bool level, uint32_t duration,
                    triada_static_frame_t* fr) {
    bool fire = false;
    switch (r->p_step) {
    case PR_RESET:
        if ((!level) && (STATIC_DD(duration, PR_TE_SHORT * 36u) < PR_TE_DELTA * 36u)) {
            r->p_step = PR_SAVE_DURATION;
            r->p_data = 0u;
            r->p_bits = 0u;
            r->p_te = 0u;
            r->p_guard = PR_GUARD_DEFAULT;
        }
        break;
    case PR_SAVE_DURATION:
        if (level) {
            r->p_te_last = duration;
            r->p_te += duration;
            r->p_step = PR_CHECK_DURATION;
        }
        break;
    case PR_CHECK_DURATION:
        if (!level) {
            if (duration >= (PR_TE_LONG * 2u)) {
                r->p_step = PR_SAVE_DURATION;
                if (r->p_bits == PR_MIN_BITS) {
                    if ((r->p_last_data == r->p_data) && r->p_last_data) {
                        r->p_te /= ((uint32_t)r->p_bits * 4u + 1u);
                        r->p_guard = (uint32_t)static_roundf((float)duration / (float)r->p_te);
                        if ((r->p_guard < 15u) || (r->p_guard > 72u)) {
                            r->p_guard = PR_GUARD_DEFAULT;
                        }
                        fr->valid = true;
                        fr->id = TRIADA_STATIC_PRINCETON;
                        strcpy(fr->protocol, "Princeton");
                        fr->key = r->p_data;
                        fr->bit_count = r->p_bits;
                        fr->te_us = (r->p_te > 65535u) ? 65535u : (uint16_t)r->p_te;
                        fr->guard = (uint8_t)((r->p_guard > 255u) ? 255u : r->p_guard);
                        fire = true;
                    }
                    r->p_last_data = r->p_data;
                }
                r->p_data = 0u;
                r->p_bits = 0u;
                r->p_te = 0u;
                break;
            }
            r->p_te += duration;
            if ((STATIC_DD(r->p_te_last, PR_TE_SHORT) < PR_TE_DELTA) &&
                (STATIC_DD(duration, PR_TE_LONG) < PR_TE_DELTA * 3u)) {
                r->p_data = (r->p_data << 1) | 0u;
                r->p_bits++;
                r->p_step = PR_SAVE_DURATION;
            } else if ((STATIC_DD(r->p_te_last, PR_TE_LONG) < PR_TE_DELTA * 3u) &&
                       (STATIC_DD(duration, PR_TE_SHORT) < PR_TE_DELTA)) {
                r->p_data = (r->p_data << 1) | 1u;
                r->p_bits++;
                r->p_step = PR_SAVE_DURATION;
            } else {
                r->p_step = PR_RESET;
            }
        } else {
            r->p_step = PR_RESET;
        }
        break;
    default:
        r->p_step = PR_RESET;
        break;
    }
    return fire;
}

/* ------------------------------------------------------------------ */
/* CAME (came.c)                                                       */
/* ------------------------------------------------------------------ */

#define CAME_TE_SHORT 320u
#define CAME_TE_LONG 640u
#define CAME_TE_DELTA 150u
#define CAME_MIN_BITS 12u

enum { CAME_RESET = 0, CAME_FOUND_START_BIT = 1, CAME_SAVE_DURATION = 2, CAME_CHECK_DURATION = 3 };

static bool came_feed(triada_static_rx_t* r, bool level, uint32_t duration,
                      triada_static_frame_t* fr) {
    bool fire = false;
    switch (r->c_step) {
    case CAME_RESET:
        if ((!level) && (STATIC_DD(duration, CAME_TE_SHORT * 56u) < CAME_TE_DELTA * 63u)) {
            r->c_step = CAME_FOUND_START_BIT;
        }
        break;
    case CAME_FOUND_START_BIT:
        if (!level) {
            break;
        } else if (STATIC_DD(duration, CAME_TE_SHORT) < CAME_TE_DELTA) {
            r->c_step = CAME_SAVE_DURATION;
            r->c_data = 0u;
            r->c_bits = 0u;
        } else {
            r->c_step = CAME_RESET;
        }
        break;
    case CAME_SAVE_DURATION:
        if (!level) {
            if (duration >= (CAME_TE_SHORT * 4u)) {
                r->c_step = CAME_FOUND_START_BIT;
                if ((r->c_bits == CAME_MIN_BITS) || (r->c_bits == 18u) || (r->c_bits == 25u) ||
                    (r->c_bits == 42u) || (r->c_bits == 24u)) {
                    fr->valid = true;
                    fr->id = TRIADA_STATIC_CAME;
                    strcpy(fr->protocol, "CAME");
                    fr->key = r->c_data;
                    fr->bit_count = r->c_bits;
                    fr->te_us = (uint16_t)CAME_TE_SHORT;
                    fr->guard = 0u;
                    fire = true;
                }
                break;
            }
            r->c_te_last = duration;
            r->c_step = CAME_CHECK_DURATION;
        } else {
            r->c_step = CAME_RESET;
        }
        break;
    case CAME_CHECK_DURATION:
        if (level) {
            if ((STATIC_DD(r->c_te_last, CAME_TE_SHORT) < CAME_TE_DELTA) &&
                (STATIC_DD(duration, CAME_TE_LONG) < CAME_TE_DELTA)) {
                r->c_data = (r->c_data << 1) | 0u;
                r->c_bits++;
                r->c_step = CAME_SAVE_DURATION;
            } else if ((STATIC_DD(r->c_te_last, CAME_TE_LONG) < CAME_TE_DELTA) &&
                       (STATIC_DD(duration, CAME_TE_SHORT) < CAME_TE_DELTA)) {
                r->c_data = (r->c_data << 1) | 1u;
                r->c_bits++;
                r->c_step = CAME_SAVE_DURATION;
            } else {
                r->c_step = CAME_RESET;
            }
        } else {
            r->c_step = CAME_RESET;
        }
        break;
    default:
        r->c_step = CAME_RESET;
        break;
    }
    return fire;
}

/* ------------------------------------------------------------------ */
/* Nice FLO (nice_flo.c)                                               */
/* ------------------------------------------------------------------ */

#define NF_TE_SHORT 700u
#define NF_TE_LONG 1400u
#define NF_TE_DELTA 200u
#define NF_MIN_BITS 12u

enum { NF_RESET = 0, NF_FOUND_START_BIT = 1, NF_SAVE_DURATION = 2, NF_CHECK_DURATION = 3 };

static bool nf_feed(triada_static_rx_t* r, bool level, uint32_t duration,
                    triada_static_frame_t* fr) {
    bool fire = false;
    switch (r->n_step) {
    case NF_RESET:
        if ((!level) && (STATIC_DD(duration, NF_TE_SHORT * 36u) < NF_TE_DELTA * 36u)) {
            r->n_step = NF_FOUND_START_BIT;
        }
        break;
    case NF_FOUND_START_BIT:
        if (!level) {
            break;
        } else if (STATIC_DD(duration, NF_TE_SHORT) < NF_TE_DELTA) {
            r->n_step = NF_SAVE_DURATION;
            r->n_data = 0u;
            r->n_bits = 0u;
        } else {
            r->n_step = NF_RESET;
        }
        break;
    case NF_SAVE_DURATION:
        if (!level) {
            if (duration >= (NF_TE_SHORT * 4u)) {
                r->n_step = NF_FOUND_START_BIT;
                if (r->n_bits >= NF_MIN_BITS) {
                    fr->valid = true;
                    fr->id = TRIADA_STATIC_NICE_FLO;
                    strcpy(fr->protocol, "Nice FLO");
                    fr->key = r->n_data;
                    fr->bit_count = r->n_bits;
                    fr->te_us = (uint16_t)NF_TE_SHORT;
                    fr->guard = 0u;
                    fire = true;
                }
                break;
            }
            r->n_te_last = duration;
            r->n_step = NF_CHECK_DURATION;
        } else {
            r->n_step = NF_RESET;
        }
        break;
    case NF_CHECK_DURATION:
        if (level) {
            if ((STATIC_DD(r->n_te_last, NF_TE_SHORT) < NF_TE_DELTA) &&
                (STATIC_DD(duration, NF_TE_LONG) < NF_TE_DELTA)) {
                r->n_data = (r->n_data << 1) | 0u;
                r->n_bits++;
                r->n_step = NF_SAVE_DURATION;
            } else if ((STATIC_DD(r->n_te_last, NF_TE_LONG) < NF_TE_DELTA) &&
                       (STATIC_DD(duration, NF_TE_SHORT) < NF_TE_DELTA)) {
                r->n_data = (r->n_data << 1) | 1u;
                r->n_bits++;
                r->n_step = NF_SAVE_DURATION;
            } else {
                r->n_step = NF_RESET;
            }
        } else {
            r->n_step = NF_RESET;
        }
        break;
    default:
        r->n_step = NF_RESET;
        break;
    }
    return fire;
}

/* ------------------------------------------------------------------ */
/* GateTX (gate_tx.c)                                                  */
/* ------------------------------------------------------------------ */

#define GT_TE_SHORT 350u
#define GT_TE_LONG 700u
#define GT_TE_DELTA 100u
#define GT_MIN_BITS 24u

enum { GT_RESET = 0, GT_FOUND_START_BIT = 1, GT_SAVE_DURATION = 2, GT_CHECK_DURATION = 3 };

static bool gt_feed(triada_static_rx_t* r, bool level, uint32_t duration,
                    triada_static_frame_t* fr) {
    bool fire = false;
    switch (r->g_step) {
    case GT_RESET:
        if ((!level) && (STATIC_DD(duration, GT_TE_SHORT * 47u) < GT_TE_DELTA * 47u)) {
            r->g_step = GT_FOUND_START_BIT;
        }
        break;
    case GT_FOUND_START_BIT:
        if (level && (STATIC_DD(duration, GT_TE_LONG) < GT_TE_DELTA * 3u)) {
            r->g_step = GT_SAVE_DURATION;
            r->g_data = 0u;
            r->g_bits = 0u;
        } else {
            r->g_step = GT_RESET;
        }
        break;
    case GT_SAVE_DURATION:
        if (!level) {
            if (duration >= ((uint32_t)GT_TE_SHORT * 10u + GT_TE_DELTA)) {
                r->g_step = GT_FOUND_START_BIT;
                if (r->g_bits == GT_MIN_BITS) {
                    fr->valid = true;
                    fr->id = TRIADA_STATIC_GATETX;
                    strcpy(fr->protocol, "GateTX");
                    fr->key = r->g_data;
                    fr->bit_count = r->g_bits;
                    fr->te_us = (uint16_t)GT_TE_SHORT;
                    fr->guard = 0u;
                    fire = true;
                }
                r->g_data = 0u;
                r->g_bits = 0u;
                break;
            } else {
                r->g_te_last = duration;
                r->g_step = GT_CHECK_DURATION;
            }
        }
        break;
    case GT_CHECK_DURATION:
        if (level) {
            if ((STATIC_DD(r->g_te_last, GT_TE_SHORT) < GT_TE_DELTA) &&
                (STATIC_DD(duration, GT_TE_LONG) < GT_TE_DELTA * 3u)) {
                r->g_data = (r->g_data << 1) | 0u;
                r->g_bits++;
                r->g_step = GT_SAVE_DURATION;
            } else if ((STATIC_DD(r->g_te_last, GT_TE_LONG) < GT_TE_DELTA * 3u) &&
                       (STATIC_DD(duration, GT_TE_SHORT) < GT_TE_DELTA)) {
                r->g_data = (r->g_data << 1) | 1u;
                r->g_bits++;
                r->g_step = GT_SAVE_DURATION;
            } else {
                r->g_step = GT_RESET;
            }
        } else {
            r->g_step = GT_RESET;
        }
        break;
    default:
        r->g_step = GT_RESET;
        break;
    }
    return fire;
}

/* ------------------------------------------------------------------ */
/* Linear (linear.c)                                                   */
/* ------------------------------------------------------------------ */

#define LIN_TE_SHORT 500u
#define LIN_TE_LONG 1500u
#define LIN_TE_DELTA 350u
#define LIN_MIN_BITS 10u

enum { LIN_RESET = 0, LIN_SAVE_DURATION = 1, LIN_CHECK_DURATION = 2 };

static bool lin_feed(triada_static_rx_t* r, bool level, uint32_t duration,
                     triada_static_frame_t* fr) {
    bool fire = false;
    switch (r->l_step) {
    case LIN_RESET:
        if ((!level) && (STATIC_DD(duration, LIN_TE_SHORT * 42u) < LIN_TE_DELTA * 15u)) {
            r->l_data = 0u;
            r->l_bits = 0u;
            r->l_step = LIN_SAVE_DURATION;
        }
        break;
    case LIN_SAVE_DURATION:
        if (level) {
            r->l_te_last = duration;
            r->l_step = LIN_CHECK_DURATION;
        } else {
            r->l_step = LIN_RESET;
        }
        break;
    case LIN_CHECK_DURATION:
        if (!level) {
            if (duration >= (LIN_TE_SHORT * 5u)) {
                r->l_step = LIN_RESET;
                /* checking that the duration matches the guardtime */
                if (STATIC_DD(duration, LIN_TE_SHORT * 42u) > LIN_TE_DELTA * 15u) {
                    break;
                }
                if (STATIC_DD(r->l_te_last, LIN_TE_SHORT) < LIN_TE_DELTA) {
                    r->l_data = (r->l_data << 1) | 0u;
                    r->l_bits++;
                } else if (STATIC_DD(r->l_te_last, LIN_TE_LONG) < LIN_TE_DELTA) {
                    r->l_data = (r->l_data << 1) | 1u;
                    r->l_bits++;
                }
                if (r->l_bits == LIN_MIN_BITS) {
                    fr->valid = true;
                    fr->id = TRIADA_STATIC_LINEAR;
                    strcpy(fr->protocol, "Linear");
                    fr->key = r->l_data;
                    fr->bit_count = r->l_bits;
                    fr->te_us = (uint16_t)LIN_TE_SHORT;
                    fr->guard = 0u;
                    fire = true;
                }
                break;
            }
            if ((STATIC_DD(r->l_te_last, LIN_TE_SHORT) < LIN_TE_DELTA) &&
                (STATIC_DD(duration, LIN_TE_LONG) < LIN_TE_DELTA)) {
                r->l_data = (r->l_data << 1) | 0u;
                r->l_bits++;
                r->l_step = LIN_SAVE_DURATION;
            } else if ((STATIC_DD(r->l_te_last, LIN_TE_LONG) < LIN_TE_DELTA) &&
                       (STATIC_DD(duration, LIN_TE_SHORT) < LIN_TE_DELTA)) {
                r->l_data = (r->l_data << 1) | 1u;
                r->l_bits++;
                r->l_step = LIN_SAVE_DURATION;
            } else {
                r->l_step = LIN_RESET;
            }
        } else {
            r->l_step = LIN_RESET;
        }
        break;
    default:
        r->l_step = LIN_RESET;
        break;
    }
    return fire;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

void triada_static_rx_init(triada_static_rx_t* r) {
    if (r == NULL) {
        return;
    }
    memset(r, 0, sizeof(*r));
    r->p_guard = PR_GUARD_DEFAULT;
}

void triada_static_rx_reset(triada_static_rx_t* r) {
    if (r == NULL) {
        return;
    }
    /* Reset only the parser steps (and Princeton's last_data), exactly like
     * the reference decoders' reset() functions. */
    r->p_step = PR_RESET;
    r->p_last_data = 0u;
    r->c_step = CAME_RESET;
    r->n_step = NF_RESET;
    r->g_step = GT_RESET;
    r->l_step = LIN_RESET;
}

uint32_t triada_static_rx_feed(
    triada_static_rx_t* r,
    uint8_t level,
    uint32_t duration_us,
    triada_static_event_t* ev) {
    if (ev == NULL) {
        return 0u;
    }
    memset(ev, 0, sizeof(*ev));
    if (r == NULL) {
        return 0u;
    }
    const bool lvl = (level & 1u) != 0u;
    /* Feed every decoder the same edge (subghz_receiver_decode); store the
     * frames in registry order: GateTX, Nice FLO, CAME, Princeton, Linear. */
    if (gt_feed(r, lvl, duration_us, &ev->frames[TRIADA_STATIC_GATETX])) {
        ev->fired_mask |= (1u << TRIADA_STATIC_GATETX);
    }
    if (nf_feed(r, lvl, duration_us, &ev->frames[TRIADA_STATIC_NICE_FLO])) {
        ev->fired_mask |= (1u << TRIADA_STATIC_NICE_FLO);
    }
    if (came_feed(r, lvl, duration_us, &ev->frames[TRIADA_STATIC_CAME])) {
        ev->fired_mask |= (1u << TRIADA_STATIC_CAME);
    }
    if (pr_feed(r, lvl, duration_us, &ev->frames[TRIADA_STATIC_PRINCETON])) {
        ev->fired_mask |= (1u << TRIADA_STATIC_PRINCETON);
    }
    if (lin_feed(r, lvl, duration_us, &ev->frames[TRIADA_STATIC_LINEAR])) {
        ev->fired_mask |= (1u << TRIADA_STATIC_LINEAR);
    }
    return ev->fired_mask;
}
