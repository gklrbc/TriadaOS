/* triada_subghz_esp.c - ESP-IDF glue for the triada_subghz CC1101 backend.
 *
 * Owns the GDO0 pin (GPIO21 by default, docs/ARCH.md section 1) and implements
 * the record/replay hooks declared in triada_subghz.h on top of the ESP-IDF 5.4
 * RMT driver:
 *   - Record: an RMT RX channel at 1 MHz resolution (1 us/tick) captures the
 *     CC1101 async data stream on GDO0. Each finished receive transaction is
 *     converted to (level, duration) pairs and pushed into the device capture
 *     ring from the ISR; triada_subghz_record_poll() re-arms the next
 *     transaction, so the channel keeps sampling between polls.
 *   - Replay: an RMT TX channel drives GDO0 with the planned pulse list
 *     (triada_subghz_replay_plan()), while the CC1101 is in async TX mode
 *     (GDO0 = serial data input: low = carrier off, high = carrier on).
 *
 * Channel lifecycle is lazy: the RX channel exists only while recording, the
 * TX channel only while replaying, so both never claim the pin at the same
 * time. All RMT config structs are zero-initialized field by field, which
 * keeps them forward-compatible with future IDF versions.
 */

#include "triada_subghz.h"

#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/rmt_rx.h"
#include "driver/rmt_tx.h"
#include "esp_err.h"

/* 1 MHz channel resolution -> one tick = 1 us, matching the us duration
 * convention used across this component. */
#define SG_RMT_RESOLUTION_HZ 1000000

/* RX transaction buffer: 512 symbols = up to 1024 durations per transaction
 * (ping-pong copies the 64-block hardware memory into this buffer, so a
 * whole multi-frame burst is captured without a re-arm gap in the middle).
 * triada_subghz_record_poll() re-arms only after the transaction ends on a
 * >20 ms idle or when this buffer is full. */
#define SG_RX_SYM_CAP 512

/* Receive transaction ends when one level lasts longer than this. The RMT
 * hardware limit at 1 us resolution is 32767 us; 20 ms keeps inter-frame
 * gaps up to 20 ms inside a single transaction. */
#define SG_RX_IDLE_MAX_NS 20000000

/* Glitch filter: edges closer than 1 us are ignored (async OOK data is
 * never faster than that on the protocols this component handles). */
#define SG_RX_MIN_NS 1000

/* Prime pulse transmitted right after the TX channel is enabled: 2 ms of
 * low level covers the CC1101 IDLE->TX autocalibration window (~1 ms), so
 * the modulator never sees an undefined GDO0 level. */
#define SG_TX_PRIME_US 2000

/* RMT memory block per channel (symbols, 4 bytes each). 64 blocks are more
 * than enough for 1 us-resolution OOK streaming. */
#define SG_RMT_MEM_BLOCKS 64

static int s_gdo0_gpio = -1;
static triada_subghz_t* s_dev = NULL;

static rmt_channel_handle_t s_rx_chan = NULL;
static bool s_rx_enabled = false;
static bool s_rx_armed = false; /* a receive transaction is in flight */

static rmt_channel_handle_t s_tx_chan = NULL;
static bool s_tx_enabled = false;

static rmt_encoder_handle_t s_copy_enc = NULL;

/* RX transaction workspace (internal RAM, no DMA involved). */
static rmt_symbol_word_t s_rx_syms[SG_RX_SYM_CAP];

/* ------------------------------------------------------------------ */
/* RX: GDO0 edge capture                                                */
/* ------------------------------------------------------------------ */

/* rmt_receive() cannot be called from an ISR; record_poll() re-arms through
 * the esp_rx_poll hook when this flag shows the transaction ended. */
static bool sg_rx_done_cb(rmt_channel_handle_t chan, const rmt_rx_done_event_data_t* edata,
                          void* user_ctx) {
    (void)chan;
    triada_subghz_t* dev = (triada_subghz_t*)user_ctx;
    const rmt_symbol_word_t* sym = edata->received_symbols;
    size_t count = edata->num_symbols;
    for (size_t i = 0; i < count; i++) {
        triada_subghz_rec_feed(dev, sym[i].level0 ? 1u : 0u, (uint32_t)sym[i].duration0);
        triada_subghz_rec_feed(dev, sym[i].level1 ? 1u : 0u, (uint32_t)sym[i].duration1);
    }
    s_rx_armed = false;
    return false; /* no task wakeup; poll() notices the re-arm need */
}

static bool sg_rx_arm(void) {
    if (s_rx_chan == NULL || !s_rx_enabled || s_rx_armed) {
        return s_rx_armed;
    }
    rmt_receive_config_t rcfg;
    memset(&rcfg, 0, sizeof(rcfg));
    rcfg.signal_range_min_ns = SG_RX_MIN_NS;
    rcfg.signal_range_max_ns = SG_RX_IDLE_MAX_NS;
    if (rmt_receive(s_rx_chan, s_rx_syms, sizeof(s_rx_syms), &rcfg) != ESP_OK) {
        return false;
    }
    s_rx_armed = true;
    return true;
}

static bool sg_esp_rx_start(triada_subghz_t* dev) {
    (void)dev;
    if (s_gdo0_gpio < 0) {
        return false;
    }
    /* Make sure the pin is free for RX. */
    if (s_tx_chan != NULL && s_tx_enabled) {
        rmt_disable(s_tx_chan);
        s_tx_enabled = false;
    }
    if (s_rx_chan == NULL) {
        rmt_rx_channel_config_t rcfg;
        memset(&rcfg, 0, sizeof(rcfg));
        rcfg.clk_src = RMT_CLK_SRC_DEFAULT;
        rcfg.gpio_num = (gpio_num_t)s_gdo0_gpio;
        rcfg.mem_block_symbols = SG_RMT_MEM_BLOCKS;
        rcfg.resolution_hz = SG_RMT_RESOLUTION_HZ;
        if (rmt_new_rx_channel(&rcfg, &s_rx_chan) != ESP_OK) {
            s_rx_chan = NULL;
            return false;
        }
        rmt_rx_event_callbacks_t cbs;
        memset(&cbs, 0, sizeof(cbs));
        cbs.on_recv_done = sg_rx_done_cb;
        if (rmt_rx_register_event_callbacks(s_rx_chan, &cbs, dev) != ESP_OK) {
            rmt_del_channel(s_rx_chan);
            s_rx_chan = NULL;
            return false;
        }
    }
    if (!s_rx_enabled) {
        if (rmt_enable(s_rx_chan) != ESP_OK) {
            return false;
        }
        s_rx_enabled = true;
    }
    s_rx_armed = false;
    return sg_rx_arm();
}

static void sg_esp_rx_poll(triada_subghz_t* dev) {
    (void)dev;
    (void)sg_rx_arm();
}

static void sg_esp_rx_stop(triada_subghz_t* dev) {
    (void)dev;
    s_rx_armed = false;
    if (s_rx_chan != NULL && s_rx_enabled) {
        rmt_disable(s_rx_chan); /* aborts any in-flight transaction */
        s_rx_enabled = false;
    }
    /* Keep the channel allocated for the next record session; the pin is
     * released together with the channel on detach. */
}

/* ------------------------------------------------------------------ */
/* TX: GDO0 waveform generation                                         */
/* ------------------------------------------------------------------ */

static bool sg_copy_encoder(void) {
    if (s_copy_enc != NULL) {
        return true;
    }
    rmt_copy_encoder_config_t ccfg;
    memset(&ccfg, 0, sizeof(ccfg));
    if (rmt_new_copy_encoder(&ccfg, &s_copy_enc) != ESP_OK) {
        s_copy_enc = NULL;
        return false;
    }
    return true;
}

/* Build one rmt_symbol_word_t per pulse pair; the planner guarantees an
 * even pulse count, so every word has two defined halves. */
static size_t sg_pack_symbols(const triada_subghz_pulse_t* pulses, size_t count,
                              rmt_symbol_word_t* syms) {
    size_t words = 0;
    for (size_t i = 0; i + 1u < count; i += 2u) {
        rmt_symbol_word_t w;
        w.level0 = pulses[i].level ? 1u : 0u;
        w.duration0 = (uint32_t)pulses[i].duration_us;
        w.level1 = pulses[i + 1u].level ? 1u : 0u;
        w.duration1 = (uint32_t)pulses[i + 1u].duration_us;
        syms[words++] = w;
    }
    return words;
}

static bool sg_esp_tx_begin(triada_subghz_t* dev) {
    (void)dev;
    if (s_gdo0_gpio < 0 || !sg_copy_encoder()) {
        return false;
    }
    /* Recording and replay are mutually exclusive; drop RX first. */
    if (s_rx_chan != NULL) {
        sg_esp_rx_stop(dev);
        rmt_del_channel(s_rx_chan);
        s_rx_chan = NULL;
    }
    if (s_tx_chan == NULL) {
        rmt_tx_channel_config_t tcfg;
        memset(&tcfg, 0, sizeof(tcfg));
        tcfg.clk_src = RMT_CLK_SRC_DEFAULT;
        tcfg.gpio_num = (gpio_num_t)s_gdo0_gpio;
        tcfg.mem_block_symbols = SG_RMT_MEM_BLOCKS;
        tcfg.resolution_hz = SG_RMT_RESOLUTION_HZ;
        tcfg.trans_queue_depth = 4;
        if (rmt_new_tx_channel(&tcfg, &s_tx_chan) != ESP_OK) {
            s_tx_chan = NULL;
            return false;
        }
    }
    if (!s_tx_enabled) {
        if (rmt_enable(s_tx_chan) != ESP_OK) {
            return false;
        }
        s_tx_enabled = true;
    }
    /* Prime the line with 2 ms of low before the caller strobes STX, so the
     * modulator never samples a floating GDO0 during IDLE->TX autocal. */
    rmt_symbol_word_t prime;
    prime.level0 = 0u;
    prime.duration0 = SG_TX_PRIME_US;
    prime.level1 = 0u;
    prime.duration1 = SG_TX_PRIME_US;
    rmt_transmit_config_t tx_cfg;
    memset(&tx_cfg, 0, sizeof(tx_cfg));
    tx_cfg.loop_count = 0;
    tx_cfg.flags.eot_level = 0u; /* GDO0 low after the frame (carrier off) */
    if (rmt_transmit(s_tx_chan, s_copy_enc, &prime, sizeof(prime), &tx_cfg) != ESP_OK) {
        rmt_disable(s_tx_chan);
        s_tx_enabled = false;
        return false;
    }
    return true;
}

static bool sg_esp_tx_run(triada_subghz_t* dev, const uint16_t* durations_us, size_t count,
                          uint8_t first_level, uint8_t repeats) {
    (void)dev;
    if (s_tx_chan == NULL || !s_tx_enabled || durations_us == NULL || count == 0u || repeats == 0u) {
        return false;
    }
    size_t needed = triada_subghz_replay_plan(durations_us, count, first_level, repeats, NULL, 0);
    if (needed == 0u) {
        return false;
    }
    triada_subghz_pulse_t* pulses = (triada_subghz_pulse_t*)malloc(needed * sizeof(*pulses));
    if (pulses == NULL) {
        return false;
    }
    size_t n = triada_subghz_replay_plan(durations_us, count, first_level, repeats, pulses, needed);
    size_t words = n / 2u;
    rmt_symbol_word_t* syms = (rmt_symbol_word_t*)malloc(words * sizeof(*syms));
    if (syms == NULL) {
        free(pulses);
        return false;
    }
    words = sg_pack_symbols(pulses, n, syms);
    free(pulses);

    /* Total airtime for the wait timeout: sum of all durations per repeat. */
    uint32_t total_us = 0;
    for (uint8_t r = 0; r < repeats; r++) {
        for (size_t i = 0; i < count; i++) {
            total_us += durations_us[i];
        }
    }

    rmt_transmit_config_t tx_cfg;
    memset(&tx_cfg, 0, sizeof(tx_cfg));
    tx_cfg.loop_count = 0;
    tx_cfg.flags.eot_level = 0u;
    esp_err_t err = rmt_transmit(s_tx_chan, s_copy_enc, syms, words * sizeof(rmt_symbol_word_t),
                                 &tx_cfg);
    bool ok = (err == ESP_OK);
    if (ok) {
        /* Wait for prime + waveform; generous margin over the computed time. */
        int timeout_ms = (int)(total_us / 1000u) + 1000;
        ok = (rmt_tx_wait_all_done(s_tx_chan, timeout_ms) == ESP_OK);
    }
    free(syms);
    return ok;
}

static void sg_esp_tx_end(triada_subghz_t* dev) {
    (void)dev;
    if (s_tx_chan != NULL && s_tx_enabled) {
        rmt_disable(s_tx_chan);
        s_tx_enabled = false;
    }
    /* Channel kept allocated for the next replay; deleted on detach. */
}

/* ------------------------------------------------------------------ */
/* Attach / detach                                                      */
/* ------------------------------------------------------------------ */

bool triada_subghz_esp_attach(triada_subghz_t* dev, int gdo0_gpio_num) {
    if (dev == NULL || dev->spi_txrx == NULL) {
        return false;
    }
    if (s_dev != NULL) {
        triada_subghz_esp_detach();
    }
    int pin = (gdo0_gpio_num >= 0) ? gdo0_gpio_num : TRIADA_SUBGHZ_GDO0_GPIO;
    if (pin < 0 || pin > 48) { /* ESP32-S3 GPIO range */
        return false;
    }
    /* Start from a defined pin state (input, default mux). */
    gpio_reset_pin((gpio_num_t)pin);

    s_gdo0_gpio = pin;
    s_dev = dev;
    dev->esp_rx_start = sg_esp_rx_start;
    dev->esp_rx_stop = sg_esp_rx_stop;
    dev->esp_rx_poll = sg_esp_rx_poll;
    dev->esp_tx_begin = sg_esp_tx_begin;
    dev->esp_tx_run = sg_esp_tx_run;
    dev->esp_tx_end = sg_esp_tx_end;
    return true;
}

void triada_subghz_esp_detach(void) {
    s_rx_armed = false;
    if (s_rx_chan != NULL) {
        if (s_rx_enabled) {
            rmt_disable(s_rx_chan);
        }
        rmt_del_channel(s_rx_chan);
        s_rx_chan = NULL;
    }
    s_rx_enabled = false;
    if (s_tx_chan != NULL) {
        if (s_tx_enabled) {
            rmt_disable(s_tx_chan);
        }
        rmt_del_channel(s_tx_chan);
        s_tx_chan = NULL;
    }
    s_tx_enabled = false;
    if (s_copy_enc != NULL) {
        rmt_del_encoder(s_copy_enc);
        s_copy_enc = NULL;
    }
    if (s_dev != NULL) {
        s_dev->esp_rx_start = NULL;
        s_dev->esp_rx_stop = NULL;
        s_dev->esp_rx_poll = NULL;
        s_dev->esp_tx_begin = NULL;
        s_dev->esp_tx_run = NULL;
        s_dev->esp_tx_end = NULL;
        s_dev = NULL;
    }
    s_gdo0_gpio = -1;
}
