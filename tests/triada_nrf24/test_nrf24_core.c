/* test_nrf24_core.c - host tests for components/triada_nrf24 (pure C11).
 *
 * Build (MSVC): see run_tests.bat
 *   cl /nologo /std:c11 /W4 /D_CRT_SECURE_NO_WARNINGS /Fe:test_nrf24.exe
 *      test_nrf24_core.c ..\..\components\triada_nrf24\src\triada_nrf24_core.c
 *
 * The fake transport models an nRF24L01+: a register file, a 3-deep TX FIFO
 * that drains in real time (one 32-byte frame ~ 145 us), CE history and a
 * structured log of every SPI transfer / CE edge / delay, so tests can assert
 * exact register sequences and their order.
 */

#include <stdio.h>
#include <string.h>

#include "../../components/triada_nrf24/include/triada_nrf24.h"

/* ------------------------------------------------------------------ */
/* Check harness                                                       */
/* ------------------------------------------------------------------ */

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            (void)printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            g_fail++;                                                  \
        } else {                                                       \
            g_pass++;                                                  \
        }                                                              \
    } while (0)

static int g_test_fail_base = 0;

#define RUN_TEST(fn)                                                   \
    do {                                                               \
        g_test_fail_base = g_fail;                                     \
        fn();                                                          \
        (void)printf("[%s] %s\n", (g_fail == g_test_fail_base) ? " OK " : "FAIL", #fn); \
    } while (0)

/* ------------------------------------------------------------------ */
/* Fake transport                                                      */
/* ------------------------------------------------------------------ */

#define LOG_MAX 8192

#define LG_SPI   0u
#define LG_CE    1u
#define LG_DELAY 2u

typedef struct {
    uint8_t kind; /* LG_* */
    uint8_t len;  /* SPI: transfer length; CE: level */
    uint32_t arg; /* DELAY: microseconds */
    uint8_t bytes[34];
} lent_t;

typedef struct {
    /* register file (single-byte registers) */
    uint8_t regs[32];
    uint8_t addr_p0[5];
    uint8_t addr_tx[5];
    /* TX FIFO (3 deep) */
    int tx_fifo_n;
    uint32_t fifo_acc; /* drained time accumulator */
    uint8_t last_payload[32];
    int last_payload_len;
    int payload_count_a0; /* W_TX_PAYLOAD */
    int payload_count_b0; /* W_TX_PAYLOAD_NOACK */
    int flush_tx_count;
    int flush_rx_count;
    int reuse_count;
    int transfers;
    /* CE */
    int ce;
    /* delays */
    uint64_t delay_total;
    int n_delay_60;
    int n_delay_180;
    int n_delay_140;
    int n_delay_260;
    /* behaviour flags */
    int rpd_follows_ch; /* RPD reg mirrors (RF_CH & 1) */
    int corrupt_reads;  /* R_REGISTER returns 0x00 */
    bool fail;          /* spi_txrx returns false */
    /* clock */
    uint32_t now_us;
    /* structured log */
    lent_t log[LOG_MAX];
    int log_n;
} nrf_fake_t;

static void log_push(nrf_fake_t* f, uint8_t kind, uint8_t len, uint32_t arg, const uint8_t* bytes) {
    if (f->log_n >= LOG_MAX) {
        return;
    }
    lent_t* e = &f->log[f->log_n++];
    e->kind = kind;
    e->len = len;
    e->arg = arg;
    if (bytes != NULL) {
        memcpy(e->bytes, bytes, len);
    }
}

static bool fake_txrx(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len) {
    nrf_fake_t* f = (nrf_fake_t*)ctx;
    f->now_us += 10u; /* each transfer costs 10 us of fake time */
    f->transfers++;
    if (f->fail) {
        return false;
    }
    log_push(f, LG_SPI, (uint8_t)len, 0u, tx);

    for (size_t i = 0; i < len; i++) {
        rx[i] = tx[i]; /* default MISO echo */
    }

    const uint8_t cmd = tx[0];
    if ((cmd & 0xE0u) == 0x00u || (cmd & 0xE0u) == 0x20u) {
        const uint8_t reg = (uint8_t)(cmd & 0x1Fu);
        if ((cmd & 0x20u) != 0u) {
            /* register write */
            if (len == 2u) {
                if (reg == 0x07u) {
                    f->regs[reg] &= (uint8_t)~tx[1]; /* writing 1 clears status flags */
                } else {
                    f->regs[reg] = tx[1];
                }
                if (reg == 0x05u && f->rpd_follows_ch) {
                    f->regs[0x09u] = (uint8_t)(tx[1] & 1u);
                }
            } else if (reg == 0x0Au) { /* RX_ADDR_P0 */
                for (size_t k = 1; k < len && (k - 1) < 5u; k++) {
                    f->addr_p0[k - 1] = tx[k];
                }
            } else if (reg == 0x10u) { /* TX_ADDR */
                for (size_t k = 1; k < len && (k - 1) < 5u; k++) {
                    f->addr_tx[k - 1] = tx[k];
                }
            } else {
                for (size_t k = 1; k < len; k++) {
                    const size_t idx = (size_t)reg + (k - 1u);
                    if (idx < 32u) {
                        f->regs[idx] = tx[k];
                    }
                }
            }
        } else if (len >= 2u) {
            /* register read */
            if (reg == 0x17u) {
                /* FIFO_STATUS computed live from the modeled FIFO depth */
                rx[1] = 0x01u; /* RX_EMPTY */
                if (f->tx_fifo_n == 0) {
                    rx[1] |= 0x10u; /* TX_EMPTY */
                }
                if (f->tx_fifo_n == 3) {
                    rx[1] |= 0x20u; /* TX_FULL */
                }
            } else if (f->corrupt_reads) {
                rx[1] = 0x00u;
            } else if (reg == 0x0Au) {
                rx[1] = f->addr_p0[0];
            } else if (reg == 0x10u) {
                rx[1] = f->addr_tx[0];
            } else {
                rx[1] = f->regs[reg];
            }
        }
    } else {
        switch (cmd) {
        case 0xA0u:
        case 0xB0u: {
            size_t plen = len - 1u;
            if (plen > 32u) {
                plen = 32u;
            }
            memcpy(f->last_payload, &tx[1], plen);
            f->last_payload_len = (int)plen;
            if (f->tx_fifo_n < 3) {
                f->tx_fifo_n++;
            }
            if (cmd == 0xA0u) {
                f->payload_count_a0++;
            } else {
                f->payload_count_b0++;
            }
            break;
        }
        case 0xE1u:
            f->flush_tx_count++;
            f->tx_fifo_n = 0;
            break;
        case 0xE2u:
            f->flush_rx_count++;
            break;
        case 0xE3u:
            f->reuse_count++;
            break;
        case 0xFFu:
            rx[0] = f->regs[0x07u];
            break;
        default:
            break;
        }
    }
    return true;
}

static void fake_ce(void* ctx, bool level) {
    nrf_fake_t* f = (nrf_fake_t*)ctx;
    f->ce = level ? 1 : 0;
    log_push(f, LG_CE, level ? 1u : 0u, 0u, NULL);
}

static void fake_delay(void* ctx, uint32_t us) {
    nrf_fake_t* f = (nrf_fake_t*)ctx;
    f->delay_total += us;
    f->now_us += us;
    if (us == 60u) {
        f->n_delay_60++;
    } else if (us == 180u) {
        f->n_delay_180++;
    } else if (us == 140u) {
        f->n_delay_140++;
    } else if (us == 260u) {
        f->n_delay_260++;
    }
    /* the TX FIFO drains in real time: one 32-byte frame ~ 145 us */
    f->fifo_acc += us;
    while (f->fifo_acc >= 145u && f->tx_fifo_n > 0) {
        f->fifo_acc -= 145u;
        f->tx_fifo_n--;
    }
    log_push(f, LG_DELAY, 0u, us, NULL);
}

static uint32_t fake_micros_fn(void* ctx) {
    return ((nrf_fake_t*)ctx)->now_us;
}

/* Datasheet power-on defaults + zeroed log. */
static void fake_reset(nrf_fake_t* f) {
    memset(f, 0, sizeof(*f));
    f->regs[0x00u] = 0x08u; /* CONFIG: EN_CRC */
    f->regs[0x01u] = 0x3Fu; /* EN_AA: all pipes */
    f->regs[0x02u] = 0x02u; /* EN_RXADDR: P1 */
    f->regs[0x03u] = 0x03u; /* SETUP_AW: 5 bytes */
    f->regs[0x04u] = 0x03u; /* SETUP_RETR */
    f->regs[0x05u] = 0x02u; /* RF_CH: 2 */
    f->regs[0x06u] = 0x01u; /* RF_SETUP: 1M, LNA */
    f->regs[0x07u] = 0x0Eu; /* STATUS */
    f->regs[0x17u] = 0x11u; /* FIFO_STATUS: both empty */
}

static triada_nrf24_transport_t fake_transport(nrf_fake_t* f, bool with_micros) {
    triada_nrf24_transport_t t;
    t.ctx = f;
    t.spi_txrx = fake_txrx;
    t.ce_set = fake_ce;
    t.delay_us = fake_delay;
    t.micros = with_micros ? fake_micros_fn : NULL;
    return t;
}

static void dev_setup(triada_nrf24_t* dev, nrf_fake_t* f, bool with_micros) {
    fake_reset(f);
    const triada_nrf24_transport_t t = fake_transport(f, with_micros);
    CHECK(triada_nrf24_init(dev, &t));
}

/* ------------------------------------------------------------------ */
/* Log query helpers                                                   */
/* ------------------------------------------------------------------ */

/* Find an SPI transfer whose first n bytes equal seq. */
static int log_spi_find(const nrf_fake_t* f, int from, const uint8_t* seq, int n) {
    for (int i = from; i < f->log_n; i++) {
        const lent_t* e = &f->log[i];
        if (e->kind != LG_SPI || (int)e->len < n) {
            continue;
        }
        if (memcmp(e->bytes, seq, (size_t)n) == 0) {
            return i;
        }
    }
    return -1;
}

static int find_wreg(const nrf_fake_t* f, int from, uint8_t reg, uint8_t val) {
    const uint8_t seq[2] = {(uint8_t)(0x20u | reg), val};
    return log_spi_find(f, from, seq, 2);
}

static int find_cmd(const nrf_fake_t* f, int from, uint8_t cmd) {
    return log_spi_find(f, from, &cmd, 1);
}

/* Find a payload/command transfer with a given first byte and total length. */
static int find_payload(const nrf_fake_t* f, int from, uint8_t cmd, int total_len) {
    for (int i = from; i < f->log_n; i++) {
        const lent_t* e = &f->log[i];
        if (e->kind == LG_SPI && e->len == total_len && e->bytes[0] == cmd) {
            return i;
        }
    }
    return -1;
}

static int find_ce(const nrf_fake_t* f, int from, int level) {
    for (int i = from; i < f->log_n; i++) {
        if (f->log[i].kind == LG_CE && (int)f->log[i].len == level) {
            return i;
        }
    }
    return -1;
}

static int count_ce(const nrf_fake_t* f, int level) {
    int c = 0;
    for (int i = 0; i < f->log_n; i++) {
        if (f->log[i].kind == LG_CE && (int)f->log[i].len == level) {
            c++;
        }
    }
    return c;
}

static int count_spi_cmd(const nrf_fake_t* f, uint8_t cmd) {
    int c = 0;
    for (int i = 0; i < f->log_n; i++) {
        if (f->log[i].kind == LG_SPI && f->log[i].bytes[0] == cmd) {
            c++;
        }
    }
    return c;
}

static bool ordered(int a, int b) {
    return a >= 0 && b > a;
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

static void test_init_and_probe(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;

    /* validation */
    fake_reset(&f);
    const triada_nrf24_transport_t t = fake_transport(&f, true);
    CHECK(!triada_nrf24_init(NULL, &t));
    CHECK(!triada_nrf24_init(&dev, NULL));
    {
        triada_nrf24_transport_t bad = t;
        bad.spi_txrx = NULL;
        CHECK(!triada_nrf24_init(&dev, &bad));
    }

    /* transport is copied through, including the optional micros */
    CHECK(triada_nrf24_init(&dev, &t));
    CHECK(dev.spi_txrx == fake_txrx);
    CHECK(dev.ce_set == fake_ce);
    CHECK(dev.delay_us == fake_delay);
    CHECK(dev.micros == fake_micros_fn);
    dev_setup(&dev, &f, false);
    CHECK(dev.micros == NULL);

    /* probe round-trip */
    dev_setup(&dev, &f, false);
    CHECK(triada_nrf24_probe(&dev));
    CHECK(dev.ready);
    CHECK(f.regs[0x00u] == 0x00u);       /* powered down again */
    CHECK(f.regs[0x05u] == 0x2Au);       /* RF_CH 0x2A round-trip */
    CHECK(f.delay_total == 5000u);       /* power-up wait */
    const int i_cfg = find_wreg(&f, 0, 0x00u, 0x02u);
    const int i_ch55 = find_wreg(&f, 0, 0x05u, 0x55u);
    const int i_ch2a = find_wreg(&f, 0, 0x05u, 0x2Au);
    CHECK(ordered(i_cfg, i_ch55));
    CHECK(ordered(i_ch55, i_ch2a));

    /* probe failure: SPI errors */
    dev_setup(&dev, &f, false);
    f.fail = true;
    CHECK(!triada_nrf24_probe(&dev));
    CHECK(!dev.ready);

    /* probe failure: register read-back corrupted */
    dev_setup(&dev, &f, false);
    f.corrupt_reads = 1;
    CHECK(!triada_nrf24_probe(&dev));
    CHECK(!dev.ready);
    CHECK(f.regs[0x00u] == 0x00u); /* still left powered down */
}

static void test_presets_and_names(void) {
    static const uint8_t bt[24] = {32, 34, 46, 48, 50, 52, 0,  1,  2,  4,  6,  8,
                                   22, 24, 26, 28, 30, 74, 76, 78, 80, 82, 84, 86};
    static const uint8_t wifi[13] = {12, 17, 22, 27, 32, 37, 42, 47, 52, 57, 62, 67, 72};
    size_t n = 0u;
    const uint8_t* ch;

    ch = triada_nrf_jam_preset_channels(TRIADA_NRF_JAM_BT_CLASSIC, &n);
    CHECK(n == 24u);
    CHECK(ch != NULL);
    CHECK(memcmp(ch, bt, sizeof(bt)) == 0);

    ch = triada_nrf_jam_preset_channels(TRIADA_NRF_JAM_BLE_DATA, &n);
    CHECK(n == 40u);
    CHECK(ch != NULL);
    {
        bool even_ok = true;
        for (size_t i = 0u; i < n; i++) {
            if (ch[i] != (uint8_t)(2u + 2u * i)) {
                even_ok = false;
            }
        }
        CHECK(even_ok);
    }

    ch = triada_nrf_jam_preset_channels(TRIADA_NRF_JAM_MOUSE, &n);
    CHECK(n == 40u);
    CHECK(ch != NULL);
    {
        bool even_ok = true;
        for (size_t i = 0u; i < n; i++) {
            if (ch[i] != (uint8_t)(2u + 2u * i)) {
                even_ok = false;
            }
        }
        CHECK(even_ok);
    }

    ch = triada_nrf_jam_preset_channels(TRIADA_NRF_JAM_BLE_ADV, &n);
    CHECK(n == 3u);
    CHECK(ch != NULL);
    CHECK(ch[0] == 2u && ch[1] == 26u && ch[2] == 80u);

    ch = triada_nrf_jam_preset_channels(TRIADA_NRF_JAM_WIFI, &n);
    CHECK(n == 13u);
    CHECK(ch != NULL);
    CHECK(memcmp(ch, wifi, sizeof(wifi)) == 0);

    ch = triada_nrf_jam_preset_channels(TRIADA_NRF_JAM_FULL, &n);
    CHECK(ch == NULL && n == 0u); /* generated 0..84 internally */

    ch = triada_nrf_jam_preset_channels(TRIADA_NRF_JAM_FIXED_CH, &n);
    CHECK(ch == NULL && n == 0u); /* taken from cfg.fixed_ch */

    ch = triada_nrf_jam_preset_channels((triada_nrf_jam_preset_t)99, &n);
    CHECK(ch == NULL && n == 0u);

    /* names */
    CHECK(strcmp(triada_nrf_jam_preset_name(TRIADA_NRF_JAM_BT_CLASSIC), "BT Classic") == 0);
    CHECK(strcmp(triada_nrf_jam_preset_name(TRIADA_NRF_JAM_BLE_DATA), "BLE Data") == 0);
    CHECK(strcmp(triada_nrf_jam_preset_name(TRIADA_NRF_JAM_BLE_ADV), "BLE Adv") == 0);
    CHECK(strcmp(triada_nrf_jam_preset_name(TRIADA_NRF_JAM_MOUSE), "Mouse 2.4G") == 0);
    CHECK(strcmp(triada_nrf_jam_preset_name(TRIADA_NRF_JAM_FULL), "Full 2.4") == 0);
    CHECK(strcmp(triada_nrf_jam_preset_name(TRIADA_NRF_JAM_WIFI), "WiFi 2.4") == 0);
    CHECK(strcmp(triada_nrf_jam_preset_name(TRIADA_NRF_JAM_FIXED_CH), "Fixed CH") == 0);
    CHECK(strcmp(triada_nrf_jam_preset_name((triada_nrf_jam_preset_t)99), "?") == 0);

    /* strategy names */
    CHECK(strcmp(triada_nrf_jam_strategy_name(TRIADA_NRF_STRAT_AUTO), "AUTO") == 0);
    CHECK(strcmp(triada_nrf_jam_strategy_name(TRIADA_NRF_STRAT_CW), "CW") == 0);
    CHECK(strcmp(triada_nrf_jam_strategy_name(TRIADA_NRF_STRAT_CW_REUSE), "CW_REUSE") == 0);
    CHECK(strcmp(triada_nrf_jam_strategy_name(TRIADA_NRF_STRAT_FLOOD), "FLOOD") == 0);
    CHECK(strcmp(triada_nrf_jam_strategy_name(TRIADA_NRF_STRAT_NOACK_SPAM), "NOACK_SPAM") == 0);
    CHECK(strcmp(triada_nrf_jam_strategy_name((triada_nrf_jam_strategy_t)77), "?") == 0);

    /* blespam mode names */
    CHECK(strcmp(triada_nrf_blespam_mode_name(TRIADA_NRF_BLESPAM_APPLE), "APPLE") == 0);
    CHECK(strcmp(triada_nrf_blespam_mode_name(TRIADA_NRF_BLESPAM_SAMSUNG), "SAMSUNG") == 0);
    CHECK(strcmp(triada_nrf_blespam_mode_name(TRIADA_NRF_BLESPAM_GOOGLE), "GOOGLE") == 0);
    CHECK(strcmp(triada_nrf_blespam_mode_name(TRIADA_NRF_BLESPAM_MICROSOFT), "MICROSOFT") == 0);
    CHECK(strcmp(triada_nrf_blespam_mode_name(TRIADA_NRF_BLESPAM_RANDOM), "RANDOM") == 0);
    CHECK(strcmp(triada_nrf_blespam_mode_name((triada_nrf_blespam_mode_t)42), "?") == 0);
}

static void test_jam_defaults(void) {
    triada_nrf_jam_cfg_t cfg;

    for (unsigned p = 0u; p < (unsigned)TRIADA_NRF_JAM_PRESET_COUNT; p++) {
        triada_nrf_jam_defaults(&cfg, (triada_nrf_jam_preset_t)p);
        CHECK(cfg.preset == (triada_nrf_jam_preset_t)p);
        CHECK(cfg.strategy == TRIADA_NRF_STRAT_AUTO);
        CHECK(cfg.pa_level == 3u);
        CHECK(cfg.data_rate == 1u);
        CHECK(cfg.dwell_us == 0u);
        CHECK(cfg.random_hop == false);
        CHECK(cfg.burst_count == 6u);
        CHECK(cfg.fixed_ch == 37u);
    }

    /* invalid preset falls back to BT_CLASSIC */
    triada_nrf_jam_defaults(&cfg, (triada_nrf_jam_preset_t)200);
    CHECK(cfg.preset == TRIADA_NRF_JAM_BT_CLASSIC);
    triada_nrf_jam_defaults(NULL, TRIADA_NRF_JAM_BLE_ADV); /* must not crash */
}

static void test_auto_resolution(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;
    triada_nrf_jam_cfg_t cfg;

    static const triada_nrf_jam_preset_t presets[] = {
        TRIADA_NRF_JAM_BT_CLASSIC, TRIADA_NRF_JAM_BLE_DATA, TRIADA_NRF_JAM_BLE_ADV,
        TRIADA_NRF_JAM_MOUSE,      TRIADA_NRF_JAM_FULL,     TRIADA_NRF_JAM_WIFI,
        TRIADA_NRF_JAM_FIXED_CH,
    };
    for (unsigned i = 0u; i < sizeof(presets) / sizeof(presets[0]); i++) {
        dev_setup(&dev, &f, false);
        triada_nrf_jam_defaults(&cfg, presets[i]);
        CHECK(triada_nrf_jam_start(&dev, &cfg));
        const bool is_ble_adv = (presets[i] == TRIADA_NRF_JAM_BLE_ADV);
        CHECK(triada_nrf_jam_strategy(&dev) ==
              (is_ble_adv ? TRIADA_NRF_STRAT_NOACK_SPAM : TRIADA_NRF_STRAT_CW_REUSE));
        triada_nrf_jam_stop(&dev);
    }

    /* explicit strategy overrides AUTO (BLE_ADV + CW runs a plain carrier) */
    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BLE_ADV);
    cfg.strategy = TRIADA_NRF_STRAT_CW;
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    CHECK(triada_nrf_jam_strategy(&dev) == TRIADA_NRF_STRAT_CW);
    CHECK(f.regs[0x06u] == 0x9Eu); /* CONT_WAVE|PLL_LOCK|2M|PAmax, no LNA bit */
}

static void test_cw_start(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;
    triada_nrf_jam_cfg_t cfg;

    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BT_CLASSIC);
    cfg.strategy = TRIADA_NRF_STRAT_CW;
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    CHECK(dev.jamming);
    CHECK(triada_nrf_jam_current_channel(&dev) == 32u); /* first BT channel */

    /* sequence: CONFIG=0x02, 5ms, EN_AA=0, RF_CH, RF_SETUP, CE high */
    const int i_cfg = find_wreg(&f, 0, 0x00u, 0x02u);
    const int i_enaa = find_wreg(&f, 0, 0x01u, 0x00u);
    const int i_ch = find_wreg(&f, 0, 0x05u, 0x20u);
    const int i_rfs = find_wreg(&f, 0, 0x06u, 0x9Eu);
    CHECK(i_cfg == 1); /* probe-less start: first transfer is the CONFIG write */
    CHECK(ordered(i_cfg, i_enaa));
    CHECK(ordered(i_enaa, i_ch));
    CHECK(ordered(i_ch, i_rfs));
    CHECK(f.delay_total == 5000u);
    CHECK(f.regs[0x06u] == 0x9Eu); /* CONT_WAVE|PLL_LOCK|RF_DR_HIGH|PWR=3 */
    CHECK(f.regs[0x05u] == 32u);
    CHECK(f.regs[0x01u] == 0x00u);

    /* CE low then high, carrier left running */
    const int i_cel = find_ce(&f, 0, 0);
    const int i_ceh = find_ce(&f, 0, 1);
    CHECK(ordered(i_cel, i_ceh));
    CHECK(count_ce(&f, 1) == 1 && count_ce(&f, 0) == 1);
    CHECK(f.ce == 1);

    /* CW sends no payloads and never arms reuse */
    CHECK(f.payload_count_a0 == 0);
    CHECK(f.payload_count_b0 == 0);
    CHECK(f.reuse_count == 0);

    /* RF_SETUP encoding: rate/pa variants */
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BT_CLASSIC);
    cfg.strategy = TRIADA_NRF_STRAT_CW;
    cfg.data_rate = 2u; /* 250k */
    cfg.pa_level = 0u;
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    CHECK(f.regs[0x06u] == 0xB0u); /* 0x80|0x10|0x20 */

    cfg.data_rate = 0u; /* 1M */
    cfg.pa_level = 1u;
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    CHECK(f.regs[0x06u] == 0x92u); /* 0x80|0x10|0x02 */
}

static void test_cw_reuse_start(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;
    triada_nrf_jam_cfg_t cfg;

    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BT_CLASSIC);
    cfg.strategy = TRIADA_NRF_STRAT_CW_REUSE;
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    CHECK(dev.jamming);
    CHECK(triada_nrf_jam_current_channel(&dev) == 32u);

    /* exact bring-up sequence */
    const int i_cfg = find_wreg(&f, 0, 0x00u, 0x02u);
    const int i_enaa = find_wreg(&f, 0, 0x01u, 0x00u);
    const int i_retr = find_wreg(&f, 0, 0x04u, 0x00u);
    const int i_ch = find_wreg(&f, 0, 0x05u, 0x20u);
    const int i_rfs = find_wreg(&f, 0, 0x06u, 0x9Fu);
    const uint8_t txaddr[6] = {0x30u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu};
    const int i_txaddr = log_spi_find(&f, 0, txaddr, 6);
    const int i_flush = find_cmd(&f, 0, 0xE1u);
    const int i_st70 = find_wreg(&f, 0, 0x07u, 0x70u);
    const int i_pay = find_payload(&f, 0, 0xA0u, 33);
    const int i_ch2 = find_wreg(&f, i_pay + 1, 0x05u, 0x20u);

    CHECK(i_cfg == 1);
    CHECK(ordered(i_cfg, i_enaa));
    CHECK(ordered(i_enaa, i_retr));
    CHECK(ordered(i_retr, i_ch));
    CHECK(ordered(i_ch, i_rfs));
    CHECK(ordered(i_rfs, i_txaddr));
    CHECK(ordered(i_txaddr, i_flush));
    CHECK(ordered(i_flush, i_st70));
    CHECK(ordered(i_st70, i_pay));
    CHECK(ordered(i_pay, i_ch2));

    /* the payload is 32 x 0xFF */
    {
        bool all_ff = true;
        const lent_t* e = &f.log[i_pay];
        for (int k = 1; k < 33; k++) {
            if (e->bytes[k] != 0xFFu) {
                all_ff = false;
            }
        }
        CHECK(all_ff);
    }

    /* CE pattern: low, high, 1000 us, low, STATUS=0x10, REUSE_TX_PL, high */
    const int i_ce1 = find_ce(&f, 0, 1);
    CHECK(i_ce1 > i_ch2);
    CHECK(f.log[i_ce1 + 1].kind == LG_DELAY && f.log[i_ce1 + 1].arg == 1000u);
    const int i_ce2f = find_ce(&f, i_ce1 + 1, 0);
    const int i_st10 = find_wreg(&f, 0, 0x07u, 0x10u);
    const int i_reuse = find_cmd(&f, 0, 0xE3u);
    const int i_ce2 = find_ce(&f, i_ce2f + 1, 1);
    CHECK(i_ce2f > 0);
    CHECK(ordered(i_ce2f, i_st10));
    CHECK(ordered(i_st10, i_reuse));
    CHECK(ordered(i_reuse, i_ce2));
    CHECK(count_ce(&f, 1) == 2 && count_ce(&f, 0) == 2);
    CHECK(f.ce == 1);

    CHECK(f.delay_total == 6000u); /* 5000 power-up + 1000 reuse arm */
    CHECK(f.regs[0x06u] == 0x9Fu); /* ...|LNA_HCURR, RF24 0x9F style */
    CHECK(f.reuse_count == 1);
    CHECK(f.payload_count_a0 == 1);
    CHECK(f.last_payload_len == 32);
}

static void test_flood(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;
    triada_nrf_jam_cfg_t cfg;

    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BT_CLASSIC);
    cfg.strategy = TRIADA_NRF_STRAT_FLOOD;
    cfg.burst_count = 6u;
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    CHECK(dev.jamming);

    /* bring-up sequence */
    const int i_cfg = find_wreg(&f, 0, 0x00u, 0x02u);
    const int i_enaa = find_wreg(&f, 0, 0x01u, 0x00u);
    const int i_retr = find_wreg(&f, 0, 0x04u, 0x00u);
    const int i_aw = find_wreg(&f, 0, 0x03u, 0x01u);
    const int i_rxen = find_wreg(&f, 0, 0x02u, 0x01u);
    const int i_rfs = find_wreg(&f, 0, 0x06u, 0x0Eu);
    const int i_dynpd = find_wreg(&f, 0, 0x1Cu, 0x00u);
    const int i_feat = find_wreg(&f, 0, 0x1Du, 0x00u);
    const uint8_t addr_e7_tx[4] = {0x30u, 0xE7u, 0xE7u, 0xE7u};
    const uint8_t addr_e7_rx[4] = {0x2Au, 0xE7u, 0xE7u, 0xE7u};
    const int i_txa = log_spi_find(&f, 0, addr_e7_tx, 4);
    const int i_rxa = log_spi_find(&f, 0, addr_e7_rx, 4);
    const int i_rxp = find_wreg(&f, 0, 0x11u, 0x20u);
    const int i_st70 = find_wreg(&f, 0, 0x07u, 0x70u);
    const int i_flush = find_cmd(&f, 0, 0xE1u);
    const int i_ch = find_wreg(&f, 0, 0x05u, 0x20u);
    CHECK(i_cfg == 1);
    CHECK(ordered(i_cfg, i_enaa));
    CHECK(ordered(i_enaa, i_retr));
    CHECK(ordered(i_retr, i_aw));
    CHECK(ordered(i_aw, i_rxen));
    CHECK(ordered(i_rxen, i_rfs));
    CHECK(ordered(i_rfs, i_dynpd));
    CHECK(ordered(i_dynpd, i_feat));
    CHECK(ordered(i_feat, i_txa));
    CHECK(ordered(i_txa, i_rxa));
    CHECK(ordered(i_rxa, i_rxp));
    CHECK(ordered(i_rxp, i_st70));
    CHECK(ordered(i_st70, i_flush));
    CHECK(ordered(i_flush, i_ch));
    CHECK(f.delay_total == 5000u);
    CHECK(count_ce(&f, 1) == 0); /* start leaves CE low */

    /* stepping: bursts of 6 payloads per hop */
    const int payloads_before = f.payload_count_a0;
    const int flush_before = f.flush_tx_count;
    triada_nrf_jam_step(&dev, 4000u); /* ~10 hops at est 440 us/hop */
    const uint32_t hops = triada_nrf_jam_hops(&dev);
    CHECK(hops >= 5u);
    CHECK(f.payload_count_a0 == payloads_before + (int)hops * 6);
    CHECK(f.flush_tx_count == flush_before + (int)hops); /* FLUSH_TX per hop */
    CHECK(f.n_delay_180 == (int)hops);                   /* tail per hop */
    CHECK(f.n_delay_60 > 0);                             /* FIFO-full waits happened */
    CHECK(count_ce(&f, 0) == 1 + 2 * (int)hops);         /* start + 2 per hop */
    CHECK(count_ce(&f, 1) == (int)hops);
    CHECK(f.ce == 0);

    /* channels advance sequentially: hop 1 lands on 34 (second BT channel) */
    const int i_ch34 = find_wreg(&f, i_ch + 1, 0x05u, 0x22u);
    CHECK(i_ch34 > 0);

    /* payloads are random garbage, not a constant fill */
    {
        bool varied = false;
        for (int k = 1; k < 32; k++) {
            if (f.last_payload[k] != f.last_payload[0]) {
                varied = true;
            }
        }
        CHECK(varied);
    }
    CHECK(f.last_payload_len == 32);
}

static void test_noack_spam(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;
    triada_nrf_jam_cfg_t cfg;

    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BLE_ADV); /* AUTO -> NOACK_SPAM */
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    CHECK(dev.jamming);
    CHECK(triada_nrf_jam_current_channel(&dev) == 2u);

    /* bring-up sequence (FAP style) */
    const int i_cfg0 = find_wreg(&f, 0, 0x00u, 0x00u);
    const int i_st70 = find_wreg(&f, 0, 0x07u, 0x70u);
    const int i_enaa = find_wreg(&f, 0, 0x01u, 0x00u);
    const int i_dynpd = find_wreg(&f, 0, 0x1Cu, 0x3Fu);
    const int i_feat = find_wreg(&f, 0, 0x1Du, 0x05u);
    const int i_ftx = find_cmd(&f, 0, 0xE1u);
    const int i_frx = find_cmd(&f, 0, 0xE2u);
    const int i_aw = find_wreg(&f, 0, 0x03u, 0x00u);
    const uint8_t addr_tx[3] = {0x30u, 0xFFu, 0xFFu};
    const uint8_t addr_rx[3] = {0x2Au, 0xFFu, 0xFFu};
    const int i_txa = log_spi_find(&f, 0, addr_tx, 3);
    const int i_rxa = log_spi_find(&f, 0, addr_rx, 3);
    const int i_ch = find_wreg(&f, 0, 0x05u, 0x02u);
    const int i_rfs = find_wreg(&f, 0, 0x06u, 0x0Eu);
    const int i_cfg2 = find_wreg(&f, 0, 0x00u, 0x02u);
    CHECK(i_cfg0 == 1);
    CHECK(ordered(i_cfg0, i_st70));
    CHECK(ordered(i_st70, i_enaa));
    CHECK(ordered(i_enaa, i_dynpd));
    CHECK(ordered(i_dynpd, i_feat));
    CHECK(ordered(i_feat, i_ftx));
    CHECK(ordered(i_ftx, i_frx));
    CHECK(ordered(i_frx, i_aw));
    CHECK(ordered(i_aw, i_txa));
    CHECK(ordered(i_txa, i_rxa));
    CHECK(ordered(i_rxa, i_ch));
    CHECK(ordered(i_ch, i_rfs));
    CHECK(ordered(i_rfs, i_cfg2));

    /* CE goes high at the end of start and stays high during stepping */
    const int i_ceh = find_ce(&f, 0, 1);
    CHECK(i_ceh > i_cfg2);
    CHECK(f.ce == 1);

    /* step: 15 hops at 20 us/hop estimated (budget 300, dwell 0) */
    const int rises_before = count_ce(&f, 1);
    const int b0_before = f.payload_count_b0;
    triada_nrf_jam_step(&dev, 300u);
    CHECK(triada_nrf_jam_hops(&dev) == 15u);
    CHECK(f.payload_count_b0 == b0_before + 15);
    CHECK(count_ce(&f, 1) == rises_before); /* no CE toggling during hops */
    CHECK(f.ce == 1);

    /* hop packets are 3-byte {W_TX_PAYLOAD_NOACK, 0xFF, 0xFF} */
    {
        int found = 0;
        int from = i_ceh;
        for (int k = 0; k < 15; k++) {
            const uint8_t seq[3] = {0xB0u, 0xFFu, 0xFFu};
            const int idx = log_spi_find(&f, from, seq, 3);
            if (idx > 0) {
                found++;
                from = idx + 1;
            }
        }
        CHECK(found == 15);
    }

    /* channels rotate 26, 80 after the start channel 2 */
    const int i_ch26 = find_wreg(&f, i_ceh, 0x05u, 0x1Au);
    const int i_ch80 = find_wreg(&f, i_ch26 + 1, 0x05u, 0x50u);
    CHECK(ordered(i_ch26, i_ch80));
    CHECK(triada_nrf_jam_current_channel(&dev) == 2u);  /* 15 hops = 5 full rounds */
    CHECK(triada_nrf_jam_sweeps(&dev) == 5u);
}

static void test_step_budgeting(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;
    triada_nrf_jam_cfg_t cfg;

    /* micros()-based budgeting: 110 us per hop (10 us transfer + 100 us dwell) */
    dev_setup(&dev, &f, true);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BLE_ADV);
    cfg.strategy = TRIADA_NRF_STRAT_CW_REUSE;
    cfg.dwell_us = 100u;
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    triada_nrf_jam_step(&dev, 550u);
    CHECK(triada_nrf_jam_hops(&dev) == 5u);

    /* estimate path: dwell 0 -> 20 us/hop, budget 1000 -> exactly 50 hops */
    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BT_CLASSIC);
    cfg.strategy = TRIADA_NRF_STRAT_CW_REUSE;
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    triada_nrf_jam_step(&dev, 1000u);
    CHECK(triada_nrf_jam_hops(&dev) == 50u);

    /* estimate path with dwell: 20 + 200 = 220 us/hop, budget 440 -> 2 hops */
    dev_setup(&dev, &f, false);
    cfg.dwell_us = 200u;
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    triada_nrf_jam_step(&dev, 440u);
    CHECK(triada_nrf_jam_hops(&dev) == 2u);
    CHECK(f.delay_total == 5000u + 1000u + 400u); /* start (up + reuse arm) + 2 dwell hops */

    /* budget 0 still performs one hop */
    dev_setup(&dev, &f, false);
    cfg.dwell_us = 0u;
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    triada_nrf_jam_step(&dev, 0u);
    CHECK(triada_nrf_jam_hops(&dev) == 1u);

    /* hop cap: 20000 hops per call maximum */
    dev_setup(&dev, &f, false);
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    triada_nrf_jam_step(&dev, 0xFFFFFFFFu);
    CHECK(triada_nrf_jam_hops(&dev) == 20000u);
    CHECK(f.log_n <= LOG_MAX);
}

static void test_random_hop_and_sweeps(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;
    triada_nrf_jam_cfg_t cfg;
    uint8_t seen[100];
    uint8_t seq_a[20];
    uint8_t seq_b[20];
    int distinct = 0;

    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BLE_DATA);
    cfg.strategy = TRIADA_NRF_STRAT_CW; /* cheap hops */
    cfg.random_hop = true;
    CHECK(triada_nrf_jam_start(&dev, &cfg));

    memset(seen, 0, sizeof(seen));
    for (int i = 0; i < 100; i++) {
        triada_nrf_jam_step(&dev, 1u); /* 1 hop per call */
        const uint8_t ch = triada_nrf_jam_current_channel(&dev);
        CHECK((ch % 2u) == 0u && ch >= 2u && ch <= 80u); /* stays in the preset list */
        if (!seen[ch]) {
            seen[ch] = 1;
            distinct++;
        }
        if (i < 20) {
            seq_a[i] = ch;
        }
    }
    CHECK(distinct >= 5);
    CHECK(triada_nrf_jam_hops(&dev) == 100u);
    CHECK(triada_nrf_jam_sweeps(&dev) == 0u); /* random hop never counts sweeps */

    /* restart on the same device reproduces the same sequence (seeded PRNG) */
    triada_nrf_jam_stop(&dev);
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    for (int i = 0; i < 20; i++) {
        triada_nrf_jam_step(&dev, 1u);
        seq_b[i] = triada_nrf_jam_current_channel(&dev);
    }
    CHECK(memcmp(seq_a, seq_b, sizeof(seq_a)) == 0);

    /* sequential mode: sweeps counted per full pass over the list */
    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BLE_ADV); /* 3 channels */
    cfg.strategy = TRIADA_NRF_STRAT_CW;
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    triada_nrf_jam_step(&dev, 60u); /* 3 hops: 26, 80, 2 -> wrapped once */
    CHECK(triada_nrf_jam_hops(&dev) == 3u);
    CHECK(triada_nrf_jam_sweeps(&dev) == 1u);
    CHECK(triada_nrf_jam_current_channel(&dev) == 2u);
    triada_nrf_jam_step(&dev, 60u); /* 3 more hops -> wrapped again */
    CHECK(triada_nrf_jam_hops(&dev) == 6u);
    CHECK(triada_nrf_jam_sweeps(&dev) == 2u);
    CHECK(triada_nrf_jam_current_channel(&dev) == 2u);
}

static void test_fixed_ch(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;
    triada_nrf_jam_cfg_t cfg;

    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_FIXED_CH);
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    CHECK(triada_nrf_jam_current_channel(&dev) == 37u);
    CHECK(f.regs[0x05u] == 37u);
    triada_nrf_jam_step(&dev, 100u); /* 5 hops at 20 us */
    CHECK(triada_nrf_jam_hops(&dev) == 5u);
    CHECK(triada_nrf_jam_current_channel(&dev) == 37u);
    CHECK(triada_nrf_jam_sweeps(&dev) == 0u); /* single channel: no sweep metric */
    triada_nrf_jam_stop(&dev);

    /* fixed_ch is clamped into 0..84 */
    dev_setup(&dev, &f, false);
    cfg.fixed_ch = 200u;
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    CHECK(triada_nrf_jam_current_channel(&dev) == 84u);
    CHECK(f.regs[0x05u] == 84u);
}

static void test_spectrum_scan(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;
    uint8_t out[10];

    dev_setup(&dev, &f, false);
    f.rpd_follows_ch = 1;
    memset(out, 0xAA, sizeof(out));
    CHECK(triada_nrf24_spectrum_scan(&dev, 4u, out, 8u, 200u));
    for (size_t i = 0u; i < 8u; i++) {
        CHECK(out[i] == (uint8_t)((4u + (uint8_t)i) & 1u));
    }
    CHECK(f.delay_total == 8u * 200u);
    CHECK(f.n_delay_140 == 0);

    /* RX setup written once, power-down at the end */
    const int i_cfg3 = find_wreg(&f, 0, 0x00u, 0x03u);
    const int i_enaa = find_wreg(&f, 0, 0x01u, 0x00u);
    const int i_rfs = find_wreg(&f, 0, 0x06u, 0x00u); /* 1 Mbps */
    const int i_cfg0 = find_wreg(&f, i_cfg3, 0x00u, 0x00u);
    CHECK(ordered(i_cfg3, i_enaa));
    CHECK(ordered(i_enaa, i_rfs));
    CHECK(ordered(i_rfs, i_cfg0));
    CHECK(f.regs[0x00u] == 0x00u);
    CHECK(f.ce == 0);

    /* per-channel pattern: CE low, RF_CH, CE high, listen, CE low, RPD read */
    {
        const int i_ch9 = find_wreg(&f, 0, 0x05u, 9u);
        CHECK(i_ch9 > 0);
        CHECK(f.log[i_ch9 - 1].kind == LG_CE && f.log[i_ch9 - 1].len == 0u);
        CHECK(f.log[i_ch9 + 1].kind == LG_CE && f.log[i_ch9 + 1].len == 1u);
        CHECK(f.log[i_ch9 + 2].kind == LG_DELAY && f.log[i_ch9 + 2].arg == 200u);
        CHECK(f.log[i_ch9 + 3].kind == LG_CE && f.log[i_ch9 + 3].len == 0u);
        CHECK(f.log[i_ch9 + 4].kind == LG_SPI && f.log[i_ch9 + 4].bytes[0] == 0x09u);
    }

    /* listen_us below 140 is clamped up */
    CHECK(triada_nrf24_spectrum_scan(&dev, 0u, out, 3u, 100u));
    CHECK(f.n_delay_140 == 3);

    /* range clamped to channels 0..125 */
    memset(out, 0xAA, sizeof(out));
    CHECK(triada_nrf24_spectrum_scan(&dev, 120u, out, 10u, 140u));
    CHECK(f.n_delay_140 == 9); /* 3 from before + 6 (120..125) */
    CHECK(out[6] == 0xAA);     /* untouched tail */

    /* validation */
    CHECK(!triada_nrf24_spectrum_scan(&dev, 0u, NULL, 8u, 200u));
    CHECK(!triada_nrf24_spectrum_scan(&dev, 0u, out, 0u, 200u));
    CHECK(!triada_nrf24_spectrum_scan(&dev, 200u, out, 8u, 200u));
}

static void test_blespam_start_and_payloads(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;

    /* Samsung: exact frame check */
    dev_setup(&dev, &f, false);
    CHECK(triada_nrf_blespam_start(&dev, TRIADA_NRF_BLESPAM_SAMSUNG));
    CHECK(dev.spamming);
    CHECK(f.ce == 1);

    const int i_aw = find_wreg(&f, 0, 0x03u, 0x02u); /* 4-byte address */
    const uint8_t aa_tx[5] = {0x30u, 0xD6u, 0xBEu, 0x89u, 0x8Eu};
    const uint8_t aa_rx[5] = {0x2Au, 0xD6u, 0xBEu, 0x89u, 0x8Eu};
    const int i_txa = log_spi_find(&f, 0, aa_tx, 5);
    const int i_rxa = log_spi_find(&f, 0, aa_rx, 5);
    const int i_rfs = find_wreg(&f, 0, 0x06u, 0x06u); /* 1 Mbps, PA max */
    const int i_feat = find_wreg(&f, 0, 0x1Du, 0x05u);
    const int i_dynpd = find_wreg(&f, 0, 0x1Cu, 0x3Fu);
    const int i_cfg2 = find_wreg(&f, 0, 0x00u, 0x02u);
    CHECK(ordered(i_aw, i_txa));
    CHECK(ordered(i_txa, i_rxa));
    CHECK(ordered(i_rxa, i_rfs));
    CHECK(ordered(i_dynpd, i_feat));
    CHECK(ordered(i_feat, i_cfg2));

    /* one packet (budget 1 with estimate path = do at least one) */
    triada_nrf_blespam_step(&dev, 1u);
    CHECK(f.payload_count_b0 == 1);
    CHECK(f.last_payload_len == 8u + 15u); /* hdr 2 + AdvA 6 + adv 15 */
    CHECK(f.last_payload[0] == 0x42u);     /* ADV_NONCONN_IND | TxAdd */
    CHECK(f.last_payload[1] == 6u + 15u);  /* PDU length */
    CHECK((f.last_payload[7] & 0xC0u) == 0xC0u); /* static random AdvA MSB */
    {
        static const uint8_t adv[15] = {0x0Eu, 0xFFu, 0x75u, 0x00u, 0x01u, 0x00u, 0x02u,
                                        0x00u, 0x01u, 0x01u, 0xFFu, 0x00u, 0x00u, 0x43u, 0x1Au};
        CHECK(memcmp(&f.last_payload[8], adv, sizeof(adv)) == 0);
    }

    /* adv channels rotate 26 -> 80 -> 2 */
    const int from = find_ce(&f, 0, 1);
    triada_nrf_blespam_step(&dev, 244u * 3u); /* 3 more packets: ch 26, 80, 2 */
    CHECK(f.payload_count_b0 == 4);
    const int i_ch26 = find_wreg(&f, from, 0x05u, 0x1Au);
    const int i_ch80 = find_wreg(&f, i_ch26 + 1, 0x05u, 0x50u);
    const int i_ch2 = find_wreg(&f, i_ch80 + 1, 0x05u, 0x02u);
    CHECK(ordered(i_ch26, i_ch80));
    CHECK(ordered(i_ch80, i_ch2));

    /* Apple */
    CHECK(triada_nrf_blespam_start(&dev, TRIADA_NRF_BLESPAM_APPLE));
    triada_nrf_blespam_step(&dev, 1u);
    CHECK(f.last_payload_len == 8u + 21u);
    CHECK(f.last_payload[1] == 6u + 21u);
    CHECK(f.last_payload[8] == 0x14u);
    CHECK(f.last_payload[9] == 0xFFu);
    CHECK(f.last_payload[10] == 0x4Cu);
    CHECK(f.last_payload[11] == 0x00u);
    CHECK(f.last_payload[12] == 0x07u); /* ProximityPair */
    CHECK(f.last_payload[13] == 0x0Fu);
    CHECK(f.last_payload[14] == 0x00u);
    CHECK(f.last_payload[15] == 0x02u); /* AirPods id 0x0220, big-endian */
    CHECK(f.last_payload[16] == 0x20u);
    CHECK(f.last_payload[28] == 0x00u); /* tail marker (payload len 29, index 28) */

    /* Google FastPair */
    CHECK(triada_nrf_blespam_start(&dev, TRIADA_NRF_BLESPAM_GOOGLE));
    triada_nrf_blespam_step(&dev, 1u);
    CHECK(f.last_payload_len == 8u + 14u);
    CHECK(f.last_payload[1] == 6u + 14u);
    CHECK(f.last_payload[8] == 0x03u);
    CHECK(f.last_payload[9] == 0x03u);
    CHECK(f.last_payload[10] == 0x2Cu);
    CHECK(f.last_payload[11] == 0xFEu);
    CHECK(f.last_payload[12] == 0x06u);
    CHECK(f.last_payload[13] == 0x16u);
    CHECK(f.last_payload[14] == 0x2Cu);
    CHECK(f.last_payload[15] == 0xFEu);
    CHECK(f.last_payload[16] == 0x72u); /* model 0x72EF8D */
    CHECK(f.last_payload[17] == 0xEFu);
    CHECK(f.last_payload[18] == 0x8Du);
    CHECK(f.last_payload[19] == 0x02u);
    CHECK(f.last_payload[20] == 0x0Au);

    /* Microsoft SwiftPair */
    CHECK(triada_nrf_blespam_start(&dev, TRIADA_NRF_BLESPAM_MICROSOFT));
    triada_nrf_blespam_step(&dev, 1u);
    CHECK(f.last_payload_len == 8u + 18u); /* 7 + "DLL Missing" (11) */
    CHECK(f.last_payload[1] == 6u + 18u);
    CHECK(f.last_payload[8] == 17u); /* AD length: 6 header + "DLL Missing" */
    CHECK(f.last_payload[9] == 0xFFu);
    CHECK(f.last_payload[10] == 0x06u);
    CHECK(f.last_payload[11] == 0x00u);
    CHECK(f.last_payload[12] == 0x03u);
    CHECK(f.last_payload[13] == 0x00u);
    CHECK(f.last_payload[14] == 0x80u);
    CHECK(memcmp(&f.last_payload[15], "DLL Missing", 11) == 0);

    /* Random: valid shape, changes between packets */
    CHECK(triada_nrf_blespam_start(&dev, TRIADA_NRF_BLESPAM_RANDOM));
    triada_nrf_blespam_step(&dev, 1u);
    CHECK(f.last_payload[0] == 0x42u);
    CHECK((f.last_payload[7] & 0xC0u) == 0xC0u);
    CHECK(f.last_payload_len <= 32);
    CHECK(f.last_payload[1] <= 30u); /* 6 + AdvData <= 30 (AdvData <= 24) */
    {
        uint8_t prev[32];
        const int prev_len = f.last_payload_len;
        memcpy(prev, f.last_payload, (size_t)prev_len);
        triada_nrf_blespam_step(&dev, 1u);
        CHECK(memcmp(prev, f.last_payload, (size_t)f.last_payload_len) != 0);
    }

    /* invalid mode falls back to APPLE */
    CHECK(triada_nrf_blespam_start(&dev, (triada_nrf_blespam_mode_t)9));
    CHECK(dev.spam_mode == TRIADA_NRF_BLESPAM_APPLE);
    triada_nrf_blespam_step(&dev, 1u);
    CHECK(f.last_payload[8] == 0x14u);
}

static void test_blespam_budget(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;

    dev_setup(&dev, &f, false);
    CHECK(triada_nrf_blespam_start(&dev, TRIADA_NRF_BLESPAM_SAMSUNG));
    /* Samsung frame = 23 bytes -> estimated cost 60 + 8*23 = 244 us/packet */
    triada_nrf_blespam_step(&dev, 1000u);
    CHECK(f.payload_count_b0 == 5); /* 244*4=976 < 1000, 244*5=1220 >= 1000 */
    CHECK(triada_nrf_jam_hops(&dev) == 0u); /* jammer counters untouched */
    CHECK(f.n_delay_260 > 0);               /* FIFO-full waits happened */
    CHECK(f.ce == 1);                       /* CE stays high */

    /* micros()-based path */
    dev_setup(&dev, &f, true);
    CHECK(triada_nrf_blespam_start(&dev, TRIADA_NRF_BLESPAM_SAMSUNG));
    /* each packet costs 30 us of fake time: RF_CH write + FIFO_STATUS poll +
     * payload write (3 transfers x 10 us). Budget 90 -> exactly 3 packets. */
    triada_nrf_blespam_step(&dev, 90u);
    CHECK(f.payload_count_b0 == 3);
}

static void test_stop_and_power_down(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;
    triada_nrf_jam_cfg_t cfg;
    char buf[160];

    /* jam stop: CONFIG=0, RF_SETUP=0x0E, CE low, FLUSH_TX */
    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BT_CLASSIC);
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    const int flush_before = f.flush_tx_count;
    triada_nrf_jam_stop(&dev);
    CHECK(!dev.jamming);
    CHECK(f.regs[0x00u] == 0x00u);
    CHECK(f.regs[0x06u] == 0x0Eu);
    CHECK(f.ce == 0);
    CHECK(f.flush_tx_count == flush_before + 1);
    /* RF_SETUP cleared to 0x0E after CONFIG write */
    const int i_cfg0 = find_wreg(&f, 0, 0x00u, 0x00u);
    const int i_rfs = find_wreg(&f, 0, 0x06u, 0x0Eu);
    CHECK(ordered(i_cfg0, i_rfs));

    /* blespam stop */
    CHECK(triada_nrf_blespam_start(&dev, TRIADA_NRF_BLESPAM_GOOGLE));
    triada_nrf_blespam_stop(&dev);
    CHECK(!dev.spamming);
    CHECK(f.regs[0x00u] == 0x00u);
    CHECK(f.ce == 0);

    /* power down */
    CHECK(triada_nrf24_probe(&dev));
    triada_nrf24_power_down(&dev);
    CHECK(f.regs[0x00u] == 0x00u);
    CHECK(f.ce == 0);
    CHECK(!dev.jamming && !dev.spamming);

    /* NULL safety */
    triada_nrf_jam_stop(NULL);
    triada_nrf_jam_step(NULL, 100u);
    triada_nrf_blespam_stop(NULL);
    triada_nrf_blespam_step(NULL, 100u);
    triada_nrf24_power_down(NULL);
    triada_nrf24_diag(NULL, buf, sizeof(buf));
    CHECK(triada_nrf_jam_hops(NULL) == 0u);
    CHECK(triada_nrf_jam_current_channel(NULL) == 0u);
    CHECK(triada_nrf_jam_sweeps(NULL) == 0u);
    CHECK(triada_nrf_jam_strategy(NULL) == TRIADA_NRF_STRAT_AUTO);
    CHECK(!triada_nrf_jam_start(NULL, &cfg));
    CHECK(!triada_nrf_jam_start(&dev, NULL));

    /* stepping while idle generates no traffic */
    dev_setup(&dev, &f, false);
    triada_nrf_jam_step(&dev, 100u);
    triada_nrf_blespam_step(&dev, 100u);
    CHECK(f.transfers == 0);
}

static void test_diag(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;
    char buf[160];
    char small[8];

    dev_setup(&dev, &f, false);
    CHECK(triada_nrf24_probe(&dev));
    triada_nrf24_diag(&dev, buf, sizeof(buf));
    CHECK(strstr(buf, "CFG=00") != NULL);  /* powered down after probe */
    CHECK(strstr(buf, "CH=42") != NULL);   /* RF_CH 0x2A left by probe */
    CHECK(strstr(buf, "RF=") != NULL);
    CHECK(strstr(buf, "STA=") != NULL);
    CHECK(strstr(buf, "FIFO=") != NULL);
    CHECK(strstr(buf, "OBS=") != NULL);
    CHECK(strstr(buf, "RPD=") != NULL);
    CHECK(strstr(buf, "AA=") != NULL);
    CHECK(strstr(buf, "FEAT=") != NULL);
    CHECK(strstr(buf, "AW=") != NULL);
    CHECK(strstr(buf, "CE=0") != NULL);

    /* truncation is safe */
    memset(small, 'x', sizeof(small));
    triada_nrf24_diag(&dev, small, sizeof(small));
    CHECK(small[sizeof(small) - 1u] == '\0');
    CHECK(strlen(small) <= sizeof(small) - 1u);

    /* CE readback reflects the tracked level */
    {
        triada_nrf_jam_cfg_t cfg;
        triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BT_CLASSIC);
        cfg.strategy = TRIADA_NRF_STRAT_CW;
        CHECK(triada_nrf_jam_start(&dev, &cfg));
    }
    triada_nrf24_diag(&dev, buf, sizeof(buf));
    CHECK(strstr(buf, "CE=1") != NULL);
    triada_nrf_jam_stop(&dev);
    triada_nrf24_diag(&dev, buf, sizeof(buf));
    CHECK(strstr(buf, "CE=0") != NULL);

    /* degenerate buffers */
    triada_nrf24_diag(&dev, NULL, 100u);
    triada_nrf24_diag(&dev, buf, 0u);
    {
        triada_nrf24_t idle;
        memset(&idle, 0, sizeof(idle));
        triada_nrf24_diag(&idle, buf, sizeof(buf));
        CHECK(strstr(buf, "no transport") != NULL);
    }
}

static void test_full_preset_channels(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;
    triada_nrf_jam_cfg_t cfg;

    /* FULL generates 0..84 internally */
    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_FULL);
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    CHECK(triada_nrf_jam_current_channel(&dev) == 0u);
    CHECK(dev.channel_count == 85u);
    /* one sweep takes 85 hops: 20 us each -> 1700 us budget */
    triada_nrf_jam_step(&dev, 1700u);
    CHECK(triada_nrf_jam_hops(&dev) == 85u);
    CHECK(triada_nrf_jam_sweeps(&dev) == 1u);
    CHECK(triada_nrf_jam_current_channel(&dev) == 0u);

    /* cfg clamping on start */
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BT_CLASSIC);
    cfg.pa_level = 9u;
    cfg.data_rate = 7u;
    cfg.burst_count = 0u;
    cfg.strategy = (triada_nrf_jam_strategy_t)55;
    CHECK(triada_nrf_jam_start(&dev, &cfg));
    CHECK(dev.cfg.pa_level == 3u);
    CHECK(dev.cfg.data_rate == 1u);
    CHECK(dev.cfg.burst_count == 6u);
    CHECK(dev.cfg.strategy == TRIADA_NRF_STRAT_AUTO);
    triada_nrf_jam_stop(&dev);
}

/* Targeted jamming: explicit channel list (scanned AP band / activity top-N). */
static void test_jam_custom_channels(void) {
    triada_nrf24_t dev;
    nrf_fake_t f;
    triada_nrf_jam_cfg_t cfg;
    static const uint8_t target[3] = {20u, 26u, 80u};

    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BT_CLASSIC);
    cfg.strategy = TRIADA_NRF_STRAT_CW;
    CHECK(triada_nrf_jam_start_list(&dev, &cfg, target, 3u));
    CHECK(dev.jamming);
    CHECK(dev.channel_count == 3u);
    CHECK(dev.channels == target);
    CHECK(triada_nrf_jam_current_channel(&dev) == 20u);
    CHECK(f.regs[0x05u] == 20u);
    CHECK(triada_nrf_jam_strategy(&dev) == TRIADA_NRF_STRAT_CW);

    /* hops stay inside the supplied list */
    int outside = 0;
    for (int i = 0; i < 30; i++) {
        const int before = f.log_n;
        triada_nrf_jam_step(&dev, 1u); /* at least one hop per call */
        for (int k = before; k < f.log_n; k++) {
            const lent_t* e = &f.log[k];
            if (e->kind == LG_SPI && e->len >= 2u && e->bytes[0] == 0x25u) { /* W RF_CH */
                const uint8_t ch = e->bytes[1];
                if (ch != 20u && ch != 26u && ch != 80u) outside++;
            }
        }
    }
    CHECK(outside == 0);
    CHECK(triada_nrf_jam_hops(&dev) >= 30u);
    CHECK(triada_nrf_jam_current_channel(&dev) == 20u ||
          triada_nrf_jam_current_channel(&dev) == 26u ||
          triada_nrf_jam_current_channel(&dev) == 80u);
    triada_nrf_jam_stop(&dev);
    CHECK(!dev.jamming);

    /* config clamping works on the list path too */
    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BT_CLASSIC);
    cfg.strategy = TRIADA_NRF_STRAT_CW_REUSE;
    cfg.pa_level = 9u;
    cfg.burst_count = 200u;
    CHECK(triada_nrf_jam_start_list(&dev, &cfg, target, 3u));
    CHECK(dev.cfg.pa_level == 3u);
    CHECK(dev.cfg.burst_count == 32u);
    CHECK(triada_nrf_jam_strategy(&dev) == TRIADA_NRF_STRAT_CW_REUSE);
    CHECK(dev.current_channel == 20u);
    triada_nrf_jam_stop(&dev);

    /* count is capped at 128 channels */
    static uint8_t many[200];
    for (int i = 0; i < 200; i++) many[i] = (uint8_t)(i % 126);
    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BT_CLASSIC);
    cfg.strategy = TRIADA_NRF_STRAT_CW;
    CHECK(triada_nrf_jam_start_list(&dev, &cfg, many, 200u));
    CHECK(dev.channel_count == 128u);
    triada_nrf_jam_stop(&dev);

    /* single channel list */
    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_WIFI);
    cfg.strategy = TRIADA_NRF_STRAT_CW;
    CHECK(triada_nrf_jam_start_list(&dev, &cfg, &many[37], 1u));
    CHECK(dev.channel_count == 1u && dev.current_channel == 37u);
    triada_nrf_jam_step(&dev, 0u);
    CHECK(triada_nrf_jam_current_channel(&dev) == 37u);
    triada_nrf_jam_stop(&dev);

    /* invalid input */
    dev_setup(&dev, &f, false);
    triada_nrf_jam_defaults(&cfg, TRIADA_NRF_JAM_BT_CLASSIC);
    CHECK(!triada_nrf_jam_start_list(NULL, &cfg, target, 3u));
    CHECK(!triada_nrf_jam_start_list(&dev, NULL, target, 3u));
    CHECK(!triada_nrf_jam_start_list(&dev, &cfg, NULL, 3u));
    CHECK(!triada_nrf_jam_start_list(&dev, &cfg, target, 0u));
    CHECK(!dev.jamming);
    CHECK(f.transfers == 0);
}

int main(void) {
    RUN_TEST(test_init_and_probe);
    RUN_TEST(test_presets_and_names);
    RUN_TEST(test_jam_defaults);
    RUN_TEST(test_auto_resolution);
    RUN_TEST(test_cw_start);
    RUN_TEST(test_cw_reuse_start);
    RUN_TEST(test_flood);
    RUN_TEST(test_noack_spam);
    RUN_TEST(test_step_budgeting);
    RUN_TEST(test_random_hop_and_sweeps);
    RUN_TEST(test_fixed_ch);
    RUN_TEST(test_spectrum_scan);
    RUN_TEST(test_blespam_start_and_payloads);
    RUN_TEST(test_blespam_budget);
    RUN_TEST(test_stop_and_power_down);
    RUN_TEST(test_diag);
    RUN_TEST(test_full_preset_channels);
    RUN_TEST(test_jam_custom_channels);

    (void)printf("\nnrf24 core tests: %d passed, %d failed\n", g_pass, g_fail);
    (void)printf("RESULT: %s\n", (g_fail == 0) ? "PASS" : "FAIL");
    return (g_fail == 0) ? 0 : 1;
}
