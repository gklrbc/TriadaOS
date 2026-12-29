/* triada_proto_static.h - streaming ports of Momentum's static OOK protocol
 * decoders: Princeton, CAME, Nice FLO, GateTX, Linear.
 *
 * These are the exact edge-by-edge feed() state machines from
 * momentum-triada lib/subghz/protocols/{princeton,came,nice_flo,gate_tx,linear}.c
 * (pure C11, no globals, no allocation). The Read receiver feeds every
 * filtered (level, duration) edge to all five at once; a decoder that
 * completes a valid frame is reported in fired_mask and frames[id]. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TRIADA_STATIC_GATETX = 0,
    TRIADA_STATIC_NICE_FLO,
    TRIADA_STATIC_CAME,
    TRIADA_STATIC_PRINCETON,
    TRIADA_STATIC_LINEAR,
    TRIADA_STATIC_COUNT
} triada_static_id_t;

typedef struct {
    bool valid;
    triada_static_id_t id;
    char protocol[24]; /* exact Momentum names: "Princeton", "CAME", "Nice FLO", "GateTX", "Linear" */
    uint64_t key;      /* generic.data at callback time */
    uint8_t bit_count;
    uint16_t te_us;    /* 320 CAME, 700 Nice FLO, 350 GateTX, 500 Linear, computed TE Princeton */
    uint8_t guard;     /* Princeton Guard_time (TE units), else 0 */
} triada_static_frame_t;

typedef struct {
    /* Princeton */
    uint8_t p_step;
    uint32_t p_te_last;
    uint64_t p_data;
    uint8_t p_bits;
    uint32_t p_te;
    uint64_t p_last_data;
    uint32_t p_guard;
    /* CAME */
    uint8_t c_step;
    uint32_t c_te_last;
    uint64_t c_data;
    uint8_t c_bits;
    /* Nice FLO */
    uint8_t n_step;
    uint32_t n_te_last;
    uint64_t n_data;
    uint8_t n_bits;
    /* GateTX */
    uint8_t g_step;
    uint32_t g_te_last;
    uint64_t g_data;
    uint8_t g_bits;
    /* Linear */
    uint8_t l_step;
    uint32_t l_te_last;
    uint64_t l_data;
    uint8_t l_bits;
} triada_static_rx_t;

/* Results of the last triada_static_rx_feed() call. */
typedef struct {
    uint32_t fired_mask; /* bit (1u << id) per decoder that emitted a frame */
    triada_static_frame_t frames[TRIADA_STATIC_COUNT];
} triada_static_event_t;

void triada_static_rx_init(triada_static_rx_t* r);
/* subghz_receiver_reset(): reset every decoder's state (Princeton also drops
 * its last_data duplicate filter, like the reference reset()). */
void triada_static_rx_reset(triada_static_rx_t* r);

/* Feed one filtered edge. Fills *ev (must not be NULL) and returns
 * ev->fired_mask. */
uint32_t triada_static_rx_feed(
    triada_static_rx_t* r,
    uint8_t level,
    uint32_t duration_us,
    triada_static_event_t* ev);

#ifdef __cplusplus
}
#endif
