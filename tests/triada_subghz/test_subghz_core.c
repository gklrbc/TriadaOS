/* Host tests for components/triada_subghz (pure core only, MSVC /std:c11).
 *
 * Covered:
 *   - init/probe/version against a CC1101 SPI register model
 *   - frequency register math for 315/433.92/868.3/915 MHz (known values)
 *   - band/preset register tables (Flipper Ook270/Ook650 async values)
 *   - RSSI raw -> dBm conversion (datasheet formula)
 *   - RSSI spectrum scan (dynamic RSSI model, point count, settle timing)
 *   - capture ring: level runs, splitting, overflow, record lifecycle
 *   - replay planner (level parity, >32767 us splits, pad, repeats)
 *   - replay lifecycle through fake ESP hooks (STX/SIDLE, hook args)
 *   - Flipper .sub parse + serialize round trips (Princeton + RAW)
 *   - PWM frame builder (exact timings, masking, arg validation)
 *   - OOK analyzer: build->analyze round trips (12/24/32 bits), jitter,
 *     leading idle + merged frame gaps + trailing junk, inverted polarity,
 *     garbage/empty/NULL inputs
 *   - brute-force engine: start/step/stop key sequence via fake TX hooks,
 *     counters, masking, repeats clamp, TX-failure handling
 */

#include "triada_subghz.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Tiny test harness                                                    */
/* ------------------------------------------------------------------ */

static int g_checks = 0;
static int g_failed = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        g_checks++;                                                        \
        if (!(cond)) {                                                     \
            g_failed++;                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                  \
    } while (0)

#define CHECK_EQ_I(a, b)                                                   \
    do {                                                                   \
        long va_ = (long)(a);                                              \
        long vb_ = (long)(b);                                              \
        g_checks++;                                                        \
        if (va_ != vb_) {                                                  \
            g_failed++;                                                    \
            printf("FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__,        \
                   __LINE__, #a, #b, va_, vb_);                            \
        }                                                                  \
    } while (0)

/* ------------------------------------------------------------------ */
/* Fake CC1101 SPI transport                                            */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t regs[0x3F];     /* config registers 0x00..0x2E */
    uint8_t status[0x40];   /* status registers 0x30..0x3D */
    uint8_t patable[8];
    uint32_t strobes[0x40]; /* strobe counters by command byte */
    bool fail_next;         /* inject one SPI failure */
} fake_t;

static uint32_t g_delay_us = 0;

static void t_delay(void* ctx, uint32_t us) {
    (void)ctx;
    g_delay_us += us;
}

/* Dynamic RSSI: strong at the "target" frequency, weak elsewhere. */
static uint32_t g_rssi_target_hz = 433900000u;
static uint8_t g_rssi_strong = 200u; /* -> -102 dBm */
static uint8_t g_rssi_weak = 10u;    /* -> -69 dBm */

static uint8_t fake_rssi_raw(const fake_t* f) {
    uint32_t fr = ((uint32_t)f->regs[0x0D] << 16) | ((uint32_t)f->regs[0x0E] << 8) |
                  (uint32_t)f->regs[0x0F];
    uint32_t hz = triada_subghz_reg_to_freq(fr);
    uint32_t diff = (hz > g_rssi_target_hz) ? hz - g_rssi_target_hz : g_rssi_target_hz - hz;
    return (diff <= 1000u) ? g_rssi_strong : g_rssi_weak;
}

static bool fake_txrx(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len) {
    fake_t* f = (fake_t*)ctx;
    if (f->fail_next) {
        f->fail_next = false;
        return false;
    }
    if (tx == NULL || rx == NULL || len == 0u) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        rx[i] = 0;
    }
    rx[0] = 0x0F; /* chip status byte */
    uint8_t h = tx[0];
    uint8_t addr = (uint8_t)(h & 0x3Fu);
    if ((h & 0xC0u) == 0xC0u) {
        /* status read (read-burst header): value in rx[1] */
        rx[1] = (addr == 0x34u) ? fake_rssi_raw(f) : f->status[addr];
    } else if ((h & 0xC0u) == 0x80u) {
        rx[1] = f->regs[addr]; /* config register read */
    } else if ((h & 0xC0u) == 0x40u) {
        for (size_t i = 1; i < len; i++) { /* burst write */
            if (addr == 0x3Eu) {
                f->patable[i - 1u] = tx[i];
            } else if ((size_t)addr + (i - 1u) < sizeof(f->regs)) {
                f->regs[addr + (uint8_t)(i - 1u)] = tx[i];
            }
        }
    } else if (len == 1u && addr >= 0x30u && addr <= 0x3Du) {
        f->strobes[addr]++; /* strobe */
    } else if (len >= 2u) {
        if (addr == 0x3Eu) {
            f->patable[0] = tx[1];
        } else if (addr < sizeof(f->regs)) {
            f->regs[addr] = tx[1]; /* single write */
        }
    }
    return true;
}

static void fake_setup(fake_t* f, triada_subghz_t* dev) {
    static triada_subghz_transport_t t;
    t.ctx = f;
    t.spi_txrx = fake_txrx;
    t.delay_us = t_delay;
    t.spi_lock = NULL;
    t.spi_unlock = NULL;
    memset(f, 0, sizeof(*f));
    f->status[0x30] = 0x00; /* PARTNUM */
    f->status[0x31] = 0x14; /* VERSION */
    f->status[0x35] = 0x01; /* MARCSTATE = IDLE */
    g_delay_us = 0;
    CHECK(triada_subghz_init(dev, &t));
    CHECK(triada_subghz_probe(dev));
}

/* Fake ESP hooks for the record/replay plumbing tests. */
static bool g_rx_started = false;
static bool g_rx_stopped = false;
static uint32_t g_rx_polls = 0;
static bool g_tx_begun = false;
static bool g_tx_ended = false;
static size_t g_tx_run_count = 0;
static size_t g_tx_count_arg = 0;
static uint8_t g_tx_first_arg = 0;
static uint8_t g_tx_repeats_arg = 0;
static uint16_t g_tx_last_durations[160]; /* last esp_tx_run payload */
static size_t g_tx_last_len = 0;

static bool t_rx_start(triada_subghz_t* dev) {
    (void)dev;
    g_rx_started = true;
    return true;
}

static void t_rx_stop(triada_subghz_t* dev) {
    (void)dev;
    g_rx_started = false;
    g_rx_stopped = true;
}

static void t_rx_poll(triada_subghz_t* dev) {
    (void)dev;
    g_rx_polls++;
}

static bool t_tx_begin(triada_subghz_t* dev) {
    (void)dev;
    g_tx_begun = true;
    return true;
}

static bool t_tx_run(triada_subghz_t* dev, const uint16_t* durations_us, size_t count,
                     uint8_t first_level, uint8_t repeats) {
    (void)dev;
    (void)durations_us;
    g_tx_run_count++;
    g_tx_count_arg = count;
    g_tx_first_arg = first_level;
    g_tx_repeats_arg = repeats;
    /* capture the transmitted timings for frame-content assertions */
    g_tx_last_len = (count <= 160u) ? count : 160u;
    memcpy(g_tx_last_durations, durations_us, g_tx_last_len * sizeof(uint16_t));
    return true;
}

static void t_tx_end(triada_subghz_t* dev) {
    (void)dev;
    g_tx_ended = true;
}

static void t_install_hooks(triada_subghz_t* dev) {
    dev->esp_rx_start = t_rx_start;
    dev->esp_rx_stop = t_rx_stop;
    dev->esp_rx_poll = t_rx_poll;
    dev->esp_tx_begin = t_tx_begin;
    dev->esp_tx_run = t_tx_run;
    dev->esp_tx_end = t_tx_end;
}

static void t_clear_hooks(triada_subghz_t* dev) {
    dev->esp_rx_start = NULL;
    dev->esp_rx_stop = NULL;
    dev->esp_rx_poll = NULL;
    dev->esp_tx_begin = NULL;
    dev->esp_tx_run = NULL;
    dev->esp_tx_end = NULL;
}

/* ------------------------------------------------------------------ */
/* Tests                                                                */
/* ------------------------------------------------------------------ */

static void test_probe_version(void) {
    fake_t f;
    triada_subghz_t dev;
    fake_setup(&f, &dev);
    CHECK(dev.ready);
    CHECK_EQ_I(dev.version, 0x14);
    CHECK_EQ_I(dev.partnum, 0x00);
    CHECK_EQ_I(triada_subghz_version(&dev), 0x14);
    /* implausible version -> probe fails */
    f.status[0x31] = 0xFF;
    CHECK(!triada_subghz_probe(&dev));
    f.status[0x31] = 0x14;
    CHECK(triada_subghz_probe(&dev));
    char diag[128];
    triada_subghz_diag(&dev, diag, sizeof(diag));
    CHECK(strstr(diag, "CC1101") == diag);
    CHECK(strstr(diag, "0x14") != NULL);
}

static void test_freq_math(void) {
    const struct {
        uint32_t hz;
        uint32_t reg;
        uint8_t b2, b1, b0;
    } v[] = {
        {315000000u, 793994u, 0x0C, 0x1D, 0x8A},   /* 0x0C1D8A */
        {433920000u, 1093745u, 0x10, 0xB0, 0x71},  /* 0x10B071 */
        {868300000u, 2188650u, 0x21, 0x65, 0x6A},  /* 0x21656A -> 868.29997 MHz */
        {915000000u, 2306363u, 0x23, 0x31, 0x3B},  /* 0x23313B */
    };
    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        CHECK_EQ_I(triada_subghz_freq_to_reg(v[i].hz), (long)v[i].reg);
        uint8_t bytes[3] = {0, 0, 0};
        triada_subghz_reg_to_bytes(v[i].reg, bytes);
        CHECK_EQ_I(bytes[0], v[i].b2);
        CHECK_EQ_I(bytes[1], v[i].b1);
        CHECK_EQ_I(bytes[2], v[i].b0);
        /* realized frequency within one CC1101 step (396.73 Hz) + margin */
        uint32_t realized = triada_subghz_reg_to_freq(v[i].reg);
        uint32_t diff = (realized > v[i].hz) ? realized - v[i].hz : v[i].hz - realized;
        CHECK(diff <= 200u);
    }
    CHECK_EQ_I(triada_subghz_freq_to_reg(0u), 0);
    /* invalid frequency rejected on device */
    fake_t f;
    triada_subghz_t dev;
    fake_setup(&f, &dev);
    CHECK(!triada_subghz_set_frequency(&dev, 100000000u));
    CHECK(!triada_subghz_set_frequency(&dev, 2000000000u));
}

static void test_band_preset_setup(void) {
    fake_t f;
    triada_subghz_t dev;
    fake_setup(&f, &dev);

    /* band names / centers / ranges */
    CHECK_EQ_I(triada_subghz_band_center_hz(TRIADA_SUBGHZ_BAND_315), 315000000);
    CHECK_EQ_I(triada_subghz_band_center_hz(TRIADA_SUBGHZ_BAND_433), 433920000);
    CHECK_EQ_I(triada_subghz_band_center_hz(TRIADA_SUBGHZ_BAND_868), 868300000);
    CHECK_EQ_I(triada_subghz_band_center_hz(TRIADA_SUBGHZ_BAND_915), 915000000);
    uint32_t lo = 0, hi = 0;
    triada_subghz_band_range_hz(TRIADA_SUBGHZ_BAND_433, &lo, &hi);
    CHECK_EQ_I(lo, 387000000);
    CHECK_EQ_I(hi, 464000000);
    CHECK(strcmp(triada_subghz_band_name(TRIADA_SUBGHZ_BAND_868), "868.30 MHz") == 0);

    /* default preset Ook650Async applied by set_band(433) */
    CHECK(triada_subghz_set_band(&dev, TRIADA_SUBGHZ_BAND_433));
    CHECK_EQ_I(f.regs[0x0D], 0x10); /* FREQ2 */
    CHECK_EQ_I(f.regs[0x0E], 0xB0); /* FREQ1 */
    CHECK_EQ_I(f.regs[0x0F], 0x71); /* FREQ0 */
    CHECK_EQ_I(f.regs[0x02], 0x0D); /* IOCFG0 async data */
    CHECK_EQ_I(f.regs[0x08], 0x32); /* PKTCTRL0 OOK async */
    CHECK_EQ_I(f.regs[0x12], 0x30); /* MDMCFG2 ASK/OOK */
    CHECK_EQ_I(f.regs[0x10], 0x17); /* MDMCFG4 650 kHz BW */
    CHECK_EQ_I(f.regs[0x03], 0x07); /* FIFOTHR 650 */
    CHECK_EQ_I(f.regs[0x1D], 0x91); /* AGCCTRL0 650 */
    CHECK_EQ_I(f.regs[0x1B], 0x07); /* AGCCTRL2 650 */
    CHECK_EQ_I(f.regs[0x22], 0x11); /* FREND0 */
    CHECK_EQ_I(f.patable[1], 0xC0); /* PATABLE[1] */
    CHECK(f.strobes[0x36] >= 1);    /* SIDLE was strobed */

    /* Ook270Async preset keeps frequency, changes BW/AGC/FIFOTHR */
    CHECK(triada_subghz_set_preset(&dev, TRIADA_SUBGHZ_PRESET_OOK_270_ASYNC));
    CHECK_EQ_I(f.regs[0x10], 0x67); /* MDMCFG4 270 kHz BW */
    CHECK_EQ_I(f.regs[0x03], 0x47); /* FIFOTHR 270 */
    CHECK_EQ_I(f.regs[0x1D], 0x40); /* AGCCTRL0 270 */
    CHECK_EQ_I(f.regs[0x1B], 0x03); /* AGCCTRL2 270 */
    CHECK_EQ_I(f.regs[0x0D], 0x10); /* FREQ2 preserved (433.92) */

    /* custom frequency on another band */
    CHECK(triada_subghz_set_band(&dev, TRIADA_SUBGHZ_BAND_315));
    CHECK_EQ_I(f.regs[0x0D], 0x0C);
    CHECK_EQ_I(f.regs[0x0E], 0x1D);
    CHECK_EQ_I(f.regs[0x0F], 0x8A);
    CHECK(triada_subghz_set_frequency(&dev, 915000000u));
    CHECK_EQ_I(f.regs[0x0D], 0x23);
    CHECK_EQ_I(f.regs[0x0E], 0x31);
    CHECK_EQ_I(f.regs[0x0F], 0x3B);

    /* invalid enum values rejected */
    CHECK(!triada_subghz_set_band(&dev, (triada_subghz_band_t)99));
    CHECK(!triada_subghz_set_preset(&dev, (triada_subghz_preset_t)99));

    /* preset name mapping */
    triada_subghz_preset_t p = TRIADA_SUBGHZ_PRESET_COUNT;
    CHECK(triada_subghz_preset_from_name("FuriHalSubGhzPresetOok270Async", &p));
    CHECK_EQ_I(p, TRIADA_SUBGHZ_PRESET_OOK_270_ASYNC);
    CHECK(triada_subghz_preset_from_name("AM650", &p));
    CHECK_EQ_I(p, TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC);
    CHECK(!triada_subghz_preset_from_name("FuriHalSubGhzPreset2FSKDev476Async", &p));
    CHECK(strcmp(triada_subghz_preset_name(TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC),
                 "FuriHalSubGhzPresetOok650Async") == 0);
}

static void test_rssi_conversion(void) {
    CHECK_EQ_I(triada_subghz_rssi_raw_to_dbm(0u), -74);
    CHECK_EQ_I(triada_subghz_rssi_raw_to_dbm(127u), -11); /* 127/2 - 74 */
    CHECK_EQ_I(triada_subghz_rssi_raw_to_dbm(148u), -128); /* (148-256)/2 - 74 = -128 exactly */
    CHECK_EQ_I(triada_subghz_rssi_raw_to_dbm(128u), -128); /* datasheet -138, clamped */
    CHECK_EQ_I(triada_subghz_rssi_raw_to_dbm(131u), -128); /* clamped */
    CHECK_EQ_I(triada_subghz_rssi_raw_to_dbm(132u), -128); /* -136, clamped */
    CHECK_EQ_I(triada_subghz_rssi_raw_to_dbm(144u), -128); /* -130, clamped */
    CHECK_EQ_I(triada_subghz_rssi_raw_to_dbm(200u), -102); /* (200-256)/2 - 74 */
    CHECK_EQ_I(triada_subghz_rssi_raw_to_dbm(255u), -74);  /* (-1)/2 = 0, C truncation */
    CHECK_EQ_I(triada_subghz_rssi_raw_to_dbm(77u), -36);   /* 77/2 - 74 */
    int8_t dbm = 0;
    fake_t f;
    triada_subghz_t dev;
    fake_setup(&f, &dev);
    CHECK(triada_subghz_set_frequency(&dev, g_rssi_target_hz));
    CHECK(triada_subghz_read_rssi(&dev, &dbm));
    CHECK_EQ_I(dbm, -102);
    CHECK(!triada_subghz_read_rssi(&dev, NULL));
}

static void test_spectrum_scan(void) {
    fake_t f;
    triada_subghz_t dev;
    fake_setup(&f, &dev);
    CHECK(triada_subghz_set_band(&dev, TRIADA_SUBGHZ_BAND_433));

    int8_t pts[16];
    memset(pts, 0x7F, sizeof(pts));
    uint32_t used = g_delay_us;
    size_t n = triada_subghz_spectrum_scan(&dev, 433900000u, 434300000u, 100000u, pts, 16);
    CHECK_EQ_I(n, 5);
    CHECK_EQ_I(pts[0], -102); /* target frequency */
    CHECK_EQ_I(pts[1], -69);
    CHECK_EQ_I(pts[4], -69);
    /* settle delay (>= 5 x 1000 us) was spent */
    CHECK(g_delay_us - used >= 5000u);
    /* each point tuned the radio: SRX per point, SIDLE per point + final
     * (probe/preset traffic adds earlier SIDLEs, so only count SRX exactly) */
    CHECK_EQ_I(f.strobes[0x34], 5); /* SRX per point */
    CHECK(f.strobes[0x36] >= 6);    /* SIDLE per point + final */

    /* max_points clamps the sweep */
    n = triada_subghz_spectrum_scan(&dev, 433900000u, 434300000u, 100000u, pts, 3);
    CHECK_EQ_I(n, 3);

    /* invalid arguments */
    CHECK_EQ_I(triada_subghz_spectrum_scan(&dev, 434300000u, 433900000u, 100000u, pts, 16), 0);
    CHECK_EQ_I(triada_subghz_spectrum_scan(&dev, 433900000u, 433910000u, 0u, pts, 16), 0);
    CHECK_EQ_I(triada_subghz_spectrum_scan(&dev, 433900000u, 434300000u, 100000u, NULL, 16), 0);
    CHECK_EQ_I(triada_subghz_spectrum_scan(&dev, 100000000u, 434300000u, 100000u, pts, 16), 0);

    /* not probed -> refused */
    dev.ready = false;
    CHECK_EQ_I(triada_subghz_spectrum_scan(&dev, 433900000u, 434300000u, 100000u, pts, 16), 0);
}

static void test_capture_ring(void) {
    fake_t f;
    triada_subghz_t dev;
    fake_setup(&f, &dev);

    uint16_t d[64];

    /* start-low capture: [low_gap, high, low, ...] */
    triada_subghz_rec_reset(&dev);
    triada_subghz_rec_feed(&dev, 0u, 18520u);
    triada_subghz_rec_feed(&dev, 0u, 0u); /* zero ignored */
    CHECK_EQ_I(dev.rec_head, dev.rec_tail); /* nothing pushed until a change */
    triada_subghz_rec_feed(&dev, 1u, 400u);
    CHECK_EQ_I(dev.rec_first_level, 0u);
    triada_subghz_rec_feed(&dev, 0u, 800u);
    triada_subghz_rec_feed(&dev, 1u, 400u);
    CHECK_EQ_I(triada_subghz_rec_drain(&dev, d, 64), 3u);
    CHECK_EQ_I(d[0], 18520u);
    CHECK_EQ_I(d[1], 400u);
    CHECK_EQ_I(d[2], 800u);
    /* trailing run (high 400) is still pending, not pushed */

    /* start-high capture: first stored level is high */
    triada_subghz_rec_reset(&dev);
    triada_subghz_rec_feed(&dev, 1u, 250u);
    triada_subghz_rec_feed(&dev, 0u, 100u);
    CHECK_EQ_I(dev.rec_first_level, 1u);
    CHECK_EQ_I(triada_subghz_rec_drain(&dev, d, 64), 1u);
    CHECK_EQ_I(d[0], 250u);

    /* long leading idle saturates at 65535 us */
    triada_subghz_rec_reset(&dev);
    triada_subghz_rec_feed(&dev, 0u, 2000000u);
    triada_subghz_rec_feed(&dev, 1u, 200u);
    CHECK_EQ_I(triada_subghz_rec_drain(&dev, d, 64), 1u);
    CHECK_EQ_I(d[0], 65535u);

    /* every run (not only the leading one) saturates at 65535 us, keeping
     * strict HIGH/LOW alternation by index for the consumers */
    triada_subghz_rec_reset(&dev);
    triada_subghz_rec_feed(&dev, 0u, 100u);
    triada_subghz_rec_feed(&dev, 1u, 200u);
    triada_subghz_rec_feed(&dev, 0u, 130000u);
    triada_subghz_rec_feed(&dev, 1u, 100u);
    triada_subghz_rec_feed(&dev, 0u, 300000u);
    triada_subghz_rec_feed(&dev, 1u, 50u);
    CHECK_EQ_I(triada_subghz_rec_drain(&dev, d, 64), 5u);
    CHECK_EQ_I(d[0], 100u);
    CHECK_EQ_I(d[1], 200u);
    CHECK_EQ_I(d[2], 65535u);
    CHECK_EQ_I(d[3], 100u);
    CHECK_EQ_I(d[4], 65535u);

    /* drain respects max and continues afterwards; the trailing run stays
     * pending until the next level change */
    triada_subghz_rec_reset(&dev);
    triada_subghz_rec_feed(&dev, 0u, 10u);
    triada_subghz_rec_feed(&dev, 1u, 20u);
    triada_subghz_rec_feed(&dev, 0u, 30u);
    triada_subghz_rec_feed(&dev, 1u, 40u);
    CHECK_EQ_I(triada_subghz_rec_drain(&dev, d, 2u), 2u);
    CHECK_EQ_I(d[0], 10u);
    CHECK_EQ_I(d[1], 20u);
    CHECK_EQ_I(triada_subghz_rec_drain(&dev, d + 2u, 2u), 1u);
    CHECK_EQ_I(d[2], 30u);
    CHECK_EQ_I(triada_subghz_rec_drain(&dev, d + 3u, 2u), 0u); /* 40 us pending */
    triada_subghz_rec_feed(&dev, 0u, 5u); /* pushes the pending 40 us run */
    CHECK_EQ_I(triada_subghz_rec_drain(&dev, d + 3u, 2u), 1u);
    CHECK_EQ_I(d[3], 40u);

    /* overflow: fill the ring with alternating levels */
    triada_subghz_rec_reset(&dev);
    for (int i = 0; i < 4000; i++) {
        triada_subghz_rec_feed(&dev, (uint8_t)(i & 1u), 300u);
    }
    CHECK(dev.rec_overflow);
    size_t drained = triada_subghz_rec_drain(&dev, d, 64);
    CHECK_EQ_I(drained, 64u);
    CHECK_EQ_I(d[0], 300u); /* order preserved from the first entry */
    CHECK_EQ_I(dev.rec_first_level, 0u);
    /* not everything survived */
    size_t total = drained;
    size_t more;
    while ((more = triada_subghz_rec_drain(&dev, d, 64)) != 0u) {
        total += more;
    }
    CHECK(total < (size_t)4000 / 2u);
    triada_subghz_rec_reset(&dev);
    CHECK_EQ_I(triada_subghz_rec_drain(&dev, d, 64), 0u);
}

static void test_record_lifecycle(void) {
    fake_t f;
    triada_subghz_t dev;
    fake_setup(&f, &dev);
    t_install_hooks(&dev);

    uint16_t d[16];
    bool overflow = false;

    /* wrong MARCSTATE -> RX entry fails */
    f.status[0x35] = 0x01;
    CHECK(!triada_subghz_record_start(&dev, 433920000u));
    /* RX state reached -> start succeeds */
    f.status[0x35] = 0x0D;
    g_rx_started = false;
    g_rx_stopped = false;
    CHECK(triada_subghz_record_start(&dev, 433920000u));
    CHECK(g_rx_started);
    CHECK(dev.recording);
    CHECK(f.strobes[0x3A] >= 1); /* SFRX flush */
    CHECK(f.strobes[0x34] >= 1); /* SRX */
    CHECK(!dev.rec_overflow);
    CHECK_EQ_I(dev.rec_first_level, 0u);

    /* ISR feeds; poll drains and re-arms (a trailing run needs one more
     * level change before it is stored) */
    triada_subghz_rec_feed(&dev, 0u, 1000u);
    triada_subghz_rec_feed(&dev, 1u, 500u);
    triada_subghz_rec_feed(&dev, 0u, 300u);
    g_rx_polls = 0;
    CHECK_EQ_I(triada_subghz_record_poll(&dev, d, 16, &overflow), 2u);
    CHECK(!overflow);
    CHECK_EQ_I(d[0], 1000u);
    CHECK_EQ_I(d[1], 500u);
    CHECK_EQ_I(g_rx_polls, 1u);
    /* drain with no new data */
    CHECK_EQ_I(triada_subghz_record_poll(&dev, d, 16, &overflow), 0u);
    CHECK(!overflow);

    /* overflow path through the poll API */
    for (int i = 0; i < 4000; i++) {
        triada_subghz_rec_feed(&dev, (uint8_t)(i & 1u), 400u);
    }
    (void)triada_subghz_record_poll(&dev, d, 16, &overflow);
    CHECK(overflow);
    (void)triada_subghz_record_poll(&dev, d, 16, &overflow);
    CHECK(!overflow); /* sticky flag cleared by the previous poll */

    /* stop returns to IDLE and clears the state */
    triada_subghz_record_stop(&dev);
    CHECK(!dev.recording);
    CHECK(!g_rx_started);
    CHECK(g_rx_stopped);
    CHECK(f.strobes[0x36] >= 1); /* SIDLE */

    /* no hooks -> refused */
    t_clear_hooks(&dev);
    f.status[0x35] = 0x0D;
    CHECK(!triada_subghz_record_start(&dev, 433920000u));
    /* invalid frequency -> refused */
    t_install_hooks(&dev);
    CHECK(!triada_subghz_record_start(&dev, 100000000u));
    /* NULL overflow pointer is tolerated */
    f.status[0x35] = 0x0D;
    CHECK(triada_subghz_record_start(&dev, 433920000u));
    CHECK_EQ_I(triada_subghz_record_poll(&dev, d, 16, NULL), 0u);
    triada_subghz_record_stop(&dev);
}

static void test_replay_plan(void) {
    uint16_t d[8];
    triada_subghz_pulse_t p[64];

    /* simple pattern, 2 repeats, first level LOW; odd pulse count -> pad */
    d[0] = 10000u;
    d[1] = 500u;
    d[2] = 400u;
    CHECK_EQ_I(triada_subghz_replay_plan(d, 3u, 0u, 2u, NULL, 0), 8u);
    CHECK_EQ_I(triada_subghz_replay_plan(d, 3u, 0u, 2u, p, 64), 8u);
    CHECK_EQ_I(p[0].level, 0u);
    CHECK_EQ_I(p[0].duration_us, 10000u);
    CHECK_EQ_I(p[1].level, 1u);
    CHECK_EQ_I(p[1].duration_us, 500u);
    CHECK_EQ_I(p[2].level, 0u);
    CHECK_EQ_I(p[2].duration_us, 400u);
    CHECK_EQ_I(p[3].level, 0u); /* LOW pad */
    CHECK_EQ_I(p[3].duration_us, 1u);
    CHECK_EQ_I(p[4].level, 0u); /* second repeat */
    CHECK_EQ_I(p[4].duration_us, 10000u);
    CHECK_EQ_I(p[7].duration_us, 1u);

    /* first level HIGH parity */
    d[0] = 250u;
    d[1] = 100u;
    CHECK_EQ_I(triada_subghz_replay_plan(d, 2u, 1u, 1u, p, 64), 2u);
    CHECK_EQ_I(p[0].level, 1u);
    CHECK_EQ_I(p[0].duration_us, 250u);
    CHECK_EQ_I(p[1].level, 0u);
    CHECK_EQ_I(p[1].duration_us, 100u);

    /* >32767 us durations split into same-level chunks */
    d[0] = 65535u;
    CHECK_EQ_I(triada_subghz_replay_plan(d, 1u, 0u, 1u, p, 64), 4u);
    CHECK_EQ_I(p[0].duration_us, 32767u);
    CHECK_EQ_I(p[1].duration_us, 32767u);
    CHECK_EQ_I(p[2].duration_us, 1u);
    CHECK_EQ_I(p[2].level, 0u);
    CHECK_EQ_I(p[3].duration_us, 1u); /* pad */
    CHECK_EQ_I(p[3].level, 0u);

    /* zero durations are skipped */
    d[0] = 0u;
    d[1] = 500u;
    d[2] = 0u;
    CHECK_EQ_I(triada_subghz_replay_plan(d, 3u, 0u, 1u, p, 64), 2u);
    CHECK_EQ_I(p[0].level, 1u);
    CHECK_EQ_I(p[0].duration_us, 500u);
    CHECK_EQ_I(p[1].duration_us, 1u);

    /* buffer too small -> required size, nothing written */
    d[0] = 10000u;
    d[1] = 500u;
    d[2] = 400u;
    memset(p, 0xAA, sizeof(p));
    CHECK_EQ_I(triada_subghz_replay_plan(d, 3u, 0u, 2u, p, 3u), 8u);
    CHECK_EQ_I(p[0].level, (uint8_t)0xAA); /* untouched */

    /* invalid input */
    CHECK_EQ_I(triada_subghz_replay_plan(NULL, 3u, 0u, 1u, p, 64), 0u);
    CHECK_EQ_I(triada_subghz_replay_plan(d, 0u, 0u, 1u, p, 64), 0u);
    CHECK_EQ_I(triada_subghz_replay_plan(d, 3u, 0u, 0u, p, 64), 0u);
}

static void test_replay_lifecycle(void) {
    fake_t f;
    triada_subghz_t dev;
    fake_setup(&f, &dev);
    t_install_hooks(&dev);

    uint16_t d[3];
    d[0] = 20000u;
    d[1] = 400u;
    d[2] = 800u;

    /* TX state never reached -> replay fails and the TX pin is released */
    f.status[0x35] = 0x01;
    g_tx_begun = false;
    g_tx_ended = false;
    CHECK(!triada_subghz_replay(&dev, d, 3u, 433920000u, 3u));
    CHECK(g_tx_begun);  /* pin was claimed before STX ... */
    CHECK(g_tx_ended);  /* ... and released again on failure */

    /* SPI failure during TX entry -> same unwind path */
    f.status[0x35] = 0x13;
    f.fail_next = true;
    g_tx_begun = false;
    g_tx_ended = false;
    CHECK(!triada_subghz_replay(&dev, d, 3u, 433920000u, 3u));
    CHECK(g_tx_begun);
    CHECK(g_tx_ended);
    f.fail_next = false;

    /* happy path */
    f.status[0x35] = 0x13; /* MARCSTATE TX */
    g_tx_begun = false;
    g_tx_ended = false;
    g_tx_run_count = 0;
    CHECK(triada_subghz_replay(&dev, d, 3u, 433920000u, 3u));
    CHECK(g_tx_begun);
    CHECK(g_tx_ended);
    CHECK_EQ_I(g_tx_run_count, 1u);
    CHECK_EQ_I(g_tx_count_arg, 3u);
    CHECK_EQ_I(g_tx_first_arg, 0u); /* durations start at LOW level */
    CHECK_EQ_I(g_tx_repeats_arg, 3u);
    CHECK(f.strobes[0x3B] >= 1); /* SFTX flush */
    CHECK(f.strobes[0x35] >= 1); /* STX */
    CHECK(f.strobes[0x36] >= 1); /* final SIDLE */

    /* SPI failure during TX entry was covered above; oversize request check */
    CHECK(!triada_subghz_replay(&dev, d, 0u, 433920000u, 1u));

    /* no hooks -> refused */
    t_clear_hooks(&dev);
    CHECK(!triada_subghz_replay(&dev, d, 3u, 433920000u, 1u));
    t_install_hooks(&dev);

    /* invalid arguments */
    CHECK(!triada_subghz_replay(&dev, NULL, 3u, 433920000u, 1u));
    CHECK(!triada_subghz_replay(&dev, d, 3u, 433920000u, 0u));
    CHECK(!triada_subghz_replay(&dev, d, 0u, 433920000u, 1u));
    CHECK(!triada_subghz_replay(&dev, d, 3u, 100000000u, 1u));
}

/* ------------------------------------------------------------------ */
/* .sub tests                                                           */
/* ------------------------------------------------------------------ */

static const char PRINCETON_SUB[] =
    "Filetype: Flipper SubGhz Key File\n"
    "Version: 1\n"
    "Frequency: 433920000\n"
    "Preset: FuriHalSubGhzPresetOok650Async\n"
    "Protocol: Princeton\n"
    "Bit: 24\n"
    "Key: 00 00 00 00 00 95 D5 D4\n"
    "TE: 400\n";

static const char RAW_HIGH_SUB[] =
    "Filetype: Flipper SubGhz RAW File\n"
    "Version: 1\n"
    "Frequency: 433920000\n"
    "Preset: FuriHalSubGhzPresetOok650Async\n"
    "Protocol: RAW\n"
    "RAW_Data: 250 -100 250 -100\n";

static void test_princeton_roundtrip(void) {
    triada_subghz_signal_t sig;
    triada_subghz_signal_init(&sig);

    /* parse the Flipper fixture */
    CHECK(triada_subghz_sub_parse(PRINCETON_SUB, sizeof(PRINCETON_SUB) - 1u, &sig));
    CHECK(!sig.raw);
    CHECK_EQ_I(sig.frequency, 433920000u);
    CHECK(strcmp(sig.protocol, "Princeton") == 0);
    CHECK_EQ_I(sig.bit, 24u);
    CHECK_EQ_I(sig.key, 0x0095D5D4u);
    CHECK_EQ_I(sig.te, 400u);
    CHECK_EQ_I(sig.preset, TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC);
    CHECK(sig.raw_data == NULL);
    CHECK_EQ_I(sig.raw_count, 0u);

    /* serialize -> byte-identical to the fixture */
    char buf[512];
    size_t need = triada_subghz_sub_serialize(&sig, NULL, 0);
    CHECK(need > 0u);
    size_t n = triada_subghz_sub_serialize(&sig, buf, sizeof(buf));
    CHECK_EQ_I(n, need);
    CHECK_EQ_I(n, sizeof(PRINCETON_SUB) - 1u);
    CHECK(memcmp(buf, PRINCETON_SUB, n) == 0);

    /* truncated buffer -> 0 */
    CHECK_EQ_I(triada_subghz_sub_serialize(&sig, buf, n - 1u), 0u);

    /* re-parse our own output */
    triada_subghz_signal_t sig2;
    triada_subghz_signal_init(&sig2);
    CHECK(triada_subghz_sub_parse(buf, n, &sig2));
    CHECK_EQ_I(sig2.key, sig.key);
    CHECK_EQ_I(sig2.bit, sig.bit);
    CHECK_EQ_I(sig2.te, sig.te);
    CHECK_EQ_I(sig2.frequency, sig.frequency);

    /* bare-hex Key variant */
    const char* bare = "Frequency: 315000000\nPreset: AM270\nProtocol: Princeton\n"
                       "Bit: 24\nKey: ABCDEF\nTe: 350\n";
    triada_subghz_signal_t sig3;
    triada_subghz_signal_init(&sig3);
    CHECK(triada_subghz_sub_parse(bare, strlen(bare), &sig3));
    CHECK_EQ_I(sig3.key, 0x00ABCDEFu);
    CHECK_EQ_I(sig3.frequency, 315000000u);
    CHECK_EQ_I(sig3.preset, TRIADA_SUBGHZ_PRESET_OOK_270_ASYNC);
    CHECK_EQ_I(sig3.te, 350u);

    /* failures: no frequency / no protocol / RAW without data / garbage */
    triada_subghz_signal_t bad;
    triada_subghz_signal_init(&bad);
    CHECK(!triada_subghz_sub_parse("Protocol: Princeton\nBit: 24\n",
                                   strlen("Protocol: Princeton\nBit: 24\n"), &bad));
    CHECK(!triada_subghz_sub_parse("Frequency: 433920000\nBit: 24\n",
                                   strlen("Frequency: 433920000\nBit: 24\n"), &bad));
    CHECK(!triada_subghz_sub_parse("Frequency: 433920000\nProtocol: RAW\n",
                                   strlen("Frequency: 433920000\nProtocol: RAW\n"), &bad));
    CHECK(!triada_subghz_sub_parse("hello world", 11u, &bad));
    CHECK(!triada_subghz_sub_parse(NULL, 5u, &bad));
    CHECK(!triada_subghz_sub_parse(PRINCETON_SUB, 8u, &bad));

    /* unknown preset keeps Ook650 default but parses */
    const char* fsk = "Frequency: 433920000\nPreset: FuriHalSubGhzPreset2FSKDev476Async\n"
                      "Protocol: Princeton\nBit: 24\nKey: 00 00 00 00 00 00 12 34\nTE: 400\n";
    triada_subghz_signal_t sig4;
    triada_subghz_signal_init(&sig4);
    CHECK(triada_subghz_sub_parse(fsk, strlen(fsk), &sig4));
    CHECK_EQ_I(sig4.preset, TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC);
    CHECK_EQ_I(sig4.key, 0x1234u);

    /* signal_free is safe and clears the struct */
    triada_subghz_signal_free(&sig4);
    CHECK_EQ_I(sig4.frequency, 0u);
    triada_subghz_signal_free(&sig4);
    triada_subghz_signal_free(NULL);
}

static void test_raw_roundtrip(void) {
    triada_subghz_signal_t sig;
    triada_subghz_signal_init(&sig);

    /* low-first list (as recorded from GDO0) */
    uint16_t durations[6];
    durations[0] = 20000u;
    durations[1] = 400u;
    durations[2] = 800u;
    durations[3] = 400u;
    durations[4] = 800u;
    durations[5] = 20000u;

    sig.raw = true;
    strcpy(sig.protocol, "RAW");
    sig.frequency = 315000000u;
    sig.preset = (uint8_t)TRIADA_SUBGHZ_PRESET_OOK_270_ASYNC;
    sig.raw_first_level = 0u;
    sig.raw_data = durations;
    sig.raw_count = 6u;

    static const char RAW_EXPECTED[] =
        "Filetype: Flipper SubGhz RAW File\n"
        "Version: 1\n"
        "Frequency: 315000000\n"
        "Preset: FuriHalSubGhzPresetOok270Async\n"
        "Protocol: RAW\n"
        "RAW_Data: -20000 400 -800 400 -800 20000\n"; /* 6 entries from low:
                                                         the last one is high */

    char buf[512];
    size_t n = triada_subghz_sub_serialize(&sig, buf, sizeof(buf));
    CHECK(n > 0u);
    CHECK_EQ_I(n, sizeof(RAW_EXPECTED) - 1u);
    CHECK(memcmp(buf, RAW_EXPECTED, n) == 0);

    /* parse back: identical durations and start level */
    triada_subghz_signal_t back;
    triada_subghz_signal_init(&back);
    CHECK(triada_subghz_sub_parse(buf, n, &back));
    CHECK(back.raw);
    CHECK_EQ_I(back.raw_first_level, 0u);
    CHECK_EQ_I(back.raw_count, 6u);
    CHECK(memcmp(back.raw_data, durations, sizeof(durations)) == 0);
    CHECK_EQ_I(back.frequency, 315000000u);
    CHECK_EQ_I(back.preset, TRIADA_SUBGHZ_PRESET_OOK_270_ASYNC);

    /* line wrapping: >16 values split into several RAW_Data lines */
    triada_subghz_signal_t many;
    triada_subghz_signal_init(&many);
    many.raw = true;
    strcpy(many.protocol, "RAW");
    many.frequency = 433920000u;
    uint16_t big[40];
    for (size_t i = 0; i < 40u; i++) {
        big[i] = (uint16_t)(300u + i);
    }
    many.raw_data = big;
    many.raw_count = 40u;
    char big_buf[2048];
    size_t bn = triada_subghz_sub_serialize(&many, big_buf, sizeof(big_buf));
    CHECK(bn > 0u);
    triada_subghz_signal_t many_back;
    triada_subghz_signal_init(&many_back);
    CHECK(triada_subghz_sub_parse(big_buf, bn, &many_back));
    CHECK_EQ_I(many_back.raw_count, 40u);
    CHECK(many_back.raw_data != NULL);
    CHECK(memcmp(many_back.raw_data, big, sizeof(big)) == 0);

    /* starts-high file parses with first_level 1 and round-trips byte-identical */
    triada_subghz_signal_t high;
    triada_subghz_signal_init(&high);
    CHECK(triada_subghz_sub_parse(RAW_HIGH_SUB, sizeof(RAW_HIGH_SUB) - 1u, &high));
    CHECK(high.raw);
    CHECK_EQ_I(high.raw_first_level, 1u);
    CHECK_EQ_I(high.raw_count, 4u);
    CHECK_EQ_I(high.raw_data[0], 250u);
    CHECK_EQ_I(high.raw_data[1], 100u);
    size_t hn = triada_subghz_sub_serialize(&high, buf, sizeof(buf));
    CHECK_EQ_I(hn, sizeof(RAW_HIGH_SUB) - 1u);
    CHECK(memcmp(buf, RAW_HIGH_SUB, hn) == 0);

    /* multi-line RAW_Data lists + bare numeric continuation lines */
    const char* multi = "Frequency: 433920000\nPreset: FuriHalSubGhzPresetOok650Async\n"
                        "Protocol: RAW\n"
                        "RAW_Data: 250 -100 250\n"
                        "-100 250 -100\n";
    triada_subghz_signal_t m;
    triada_subghz_signal_init(&m);
    CHECK(triada_subghz_sub_parse(multi, strlen(multi), &m));
    CHECK_EQ_I(m.raw_count, 6u);
    CHECK_EQ_I(m.raw_first_level, 1u);
    CHECK_EQ_I(m.raw_data[2], 250u);
    CHECK_EQ_I(m.raw_data[3], 100u);
    CHECK_EQ_I(m.raw_data[5], 100u);

    /* oversize magnitudes clamp to the uint16 cap */
    const char* huge = "Frequency: 433920000\nProtocol: RAW\n"
                       "RAW_Data: -99999999 99999999\n";
    triada_subghz_signal_t h2;
    triada_subghz_signal_init(&h2);
    CHECK(triada_subghz_sub_parse(huge, strlen(huge), &h2));
    CHECK_EQ_I(h2.raw_count, 2u);
    CHECK_EQ_I(h2.raw_data[0], 65535u);
    CHECK_EQ_I(h2.raw_data[1], 65535u);

    /* parse into a used struct frees the previous allocation (no leak) */
    CHECK(triada_subghz_sub_parse(RAW_HIGH_SUB, sizeof(RAW_HIGH_SUB) - 1u, &back));

    /* invalid serialize inputs */
    triada_subghz_signal_t inv;
    triada_subghz_signal_init(&inv);
    inv.raw = true;
    inv.frequency = 433920000u;
    inv.raw_data = NULL;
    inv.raw_count = 0u;
    CHECK_EQ_I(triada_subghz_sub_serialize(&inv, buf, sizeof(buf)), 0u);
    inv.raw = false;
    strcpy(inv.protocol, "Kaseikyo");
    inv.bit = 12u;
    CHECK_EQ_I(triada_subghz_sub_serialize(&inv, buf, sizeof(buf)), 0u); /* unsupported */
    inv.frequency = 0u;
    CHECK_EQ_I(triada_subghz_sub_serialize(&inv, buf, sizeof(buf)), 0u);
    CHECK_EQ_I(triada_subghz_sub_serialize(NULL, buf, sizeof(buf)), 0u);

    triada_subghz_signal_free(&back);
    triada_subghz_signal_free(&many_back);
    triada_subghz_signal_free(&high);
    triada_subghz_signal_free(&m);
    triada_subghz_signal_free(&h2);
    /* sig/many borrowed their arrays from the stack: detach before free */
    sig.raw_data = NULL;
    many.raw_data = NULL;
    triada_subghz_signal_free(&sig);
    triada_subghz_signal_free(&many);
}

/* ------------------------------------------------------------------ */
/* PWM builder + analyzer + brute tests                                 */
/* ------------------------------------------------------------------ */

/* Deterministic pseudo-random generator for width jitter. */
static uint32_t g_rng = 0x12345u;

static uint32_t t_rand(void) {
    g_rng = g_rng * 1664525u + 1013904223u;
    return g_rng;
}

/* Width jitter of +-pct percent (deterministic). */
static uint32_t t_jitter(uint32_t v, int pct) {
    if (pct <= 0) {
        return v;
    }
    uint32_t span = v * (uint32_t)pct / 100u;
    uint32_t r = t_rand() % (2u * span + 1u);
    uint32_t out = v - span + r;
    return (out < 1u) ? 1u : out;
}

/* Append one duration with on-air merging: two same-level neighbours
 * combine into one duration (a capture has no edges without a level
 * change), exactly like the CC1101/GDO0 stream the analyzer sees. */
static size_t t_append(uint16_t* out, size_t cap, size_t n, uint8_t* last_level,
                       uint8_t level, uint32_t dur_us, int jitter_pct) {
    uint32_t j = t_jitter(dur_us, jitter_pct);
    uint16_t dur = (j > 65535u) ? 65535u : (uint16_t)j;
    if (n == 0u || *last_level != level) {
        if (n >= cap) {
            return n;
        }
        out[n] = dur;
        *last_level = level;
        return n + 1u;
    }
    uint32_t merged = (uint32_t)out[n - 1u] + dur;
    out[n - 1u] = (merged > 65535u) ? 65535u : (uint16_t)merged;
    return n;
}

/* Build a "captured" stream: optional leading idle LOW gap, then one PWM
 * frame per key (inter-frame gaps merged like on air), then optionally a
 * partial frame (trailing == 1) or non-pilot junk (trailing == 2). */
static size_t t_build_stream(uint16_t* out, size_t cap, const uint32_t* keys, size_t nkeys,
                             uint8_t bits, uint16_t te, int jitter_pct, uint16_t idle_us,
                             int trailing) {
    uint16_t frame[80];
    size_t n = 0;
    uint8_t last = 0;
    if (idle_us != 0u) {
        n = t_append(out, cap, n, &last, 0u, idle_us, jitter_pct);
    }
    for (size_t k = 0; k < nkeys; k++) {
        size_t fn = triada_subghz_pwm_build(keys[k], bits, te, frame, 80u);
        if (fn == 0u) {
            return 0;
        }
        for (size_t j = 0; j < fn; j++) {
            n = t_append(out, cap, n, &last, (uint8_t)(j & 1u), frame[j], jitter_pct);
        }
    }
    if (trailing == 1 && nkeys > 0u) {
        /* partial frame of another transmission: pilot + 3 bit pairs */
        (void)triada_subghz_pwm_build(0x5A3C96u, 24u, te, frame, 80u);
        for (size_t j = 0; j < 9u; j++) {
            n = t_append(out, cap, n, &last, (uint8_t)(j & 1u), frame[j], jitter_pct);
        }
    } else if (trailing == 2) {
        /* junk widths that look like neither pilot nor bit pulses */
        n = t_append(out, cap, n, &last, 1u, (uint32_t)te * 5u, jitter_pct);
        n = t_append(out, cap, n, &last, 0u, (uint32_t)te * 13u + 7u, jitter_pct);
        n = t_append(out, cap, n, &last, 1u, (uint32_t)te + 77u, jitter_pct);
        n = t_append(out, cap, n, &last, 0u, (uint32_t)te * 2u + 11u, jitter_pct);
    }
    return n;
}

/* Build an inverted-polarity capture: every frame level is flipped, so the
 * pilot becomes LOW TE + HIGH 30*TE and bits 1 = LOW 3*TE + HIGH TE,
 * 0 = LOW TE + HIGH 3*TE; the leading idle stays LOW (carrier off). */
static size_t t_build_inverted(uint16_t* out, size_t cap, const uint32_t* keys, size_t nkeys,
                               uint8_t bits, uint16_t te, uint16_t idle_us) {
    uint16_t frame[80];
    size_t n = 0;
    uint8_t last = 0;
    if (idle_us != 0u) {
        n = t_append(out, cap, n, &last, 0u, idle_us, 0);
    }
    for (size_t k = 0; k < nkeys; k++) {
        size_t fn = triada_subghz_pwm_build(keys[k], bits, te, frame, 80u);
        if (fn == 0u) {
            return 0;
        }
        for (size_t j = 0; j < fn; j++) {
            n = t_append(out, cap, n, &last, (uint8_t)((j & 1u) ^ 1u), frame[j], 0);
        }
    }
    return n;
}

static void test_pwm_build(void) {
    uint16_t d[80];

    /* 24-bit frame: exact timings, MSB-first */
    CHECK_EQ_I(triada_subghz_pwm_build(0x95D5D4u, 24u, 400u, d, 80u), 51u);
    CHECK_EQ_I(d[0], 9600u);  /* 24 * TE low gap */
    CHECK_EQ_I(d[1], 400u);   /* pilot HIGH */
    CHECK_EQ_I(d[2], 12000u); /* pilot LOW 30 * TE */
    for (int b = 0; b < 24; b++) {
        int one = (int)((0x95D5D4u >> (23 - b)) & 1u);
        size_t off = 3u + (size_t)b * 2u;
        if (one != 0) {
            CHECK_EQ_I(d[off], 1200u);
            CHECK_EQ_I(d[off + 1u], 400u);
        } else {
            CHECK_EQ_I(d[off], 400u);
            CHECK_EQ_I(d[off + 1u], 1200u);
        }
    }

    /* 32-bit all-ones frame */
    CHECK_EQ_I(triada_subghz_pwm_build(0xFFFFFFFFu, 32u, 100u, d, 80u), 67u);
    CHECK_EQ_I(d[0], 2400u);
    CHECK_EQ_I(d[1], 100u);
    CHECK_EQ_I(d[2], 3000u);
    for (size_t i = 3u; i < 67u; i += 2u) {
        CHECK_EQ_I(d[i], 300u);
        CHECK_EQ_I(d[i + 1u], 100u);
    }

    /* key masked to the low 8 bits */
    CHECK_EQ_I(triada_subghz_pwm_build(0x1FFu, 8u, 10u, d, 80u), 19u);
    for (size_t i = 3u; i < 19u; i += 2u) { /* masked key = 0xFF: all ones */
        CHECK_EQ_I(d[i], 30u);
        CHECK_EQ_I(d[i + 1u], 10u);
    }

    /* 12-bit key with leading zeros */
    CHECK_EQ_I(triada_subghz_pwm_build(0x04D2u, 12u, 200u, d, 80u), 27u);
    for (int b = 0; b < 12; b++) {
        int one = (int)((0x4D2u >> (11 - b)) & 1u);
        size_t off = 3u + (size_t)b * 2u;
        if (one != 0) {
            CHECK_EQ_I(d[off], 600u);
            CHECK_EQ_I(d[off + 1u], 200u);
        } else {
            CHECK_EQ_I(d[off], 200u);
            CHECK_EQ_I(d[off + 1u], 600u);
        }
    }

    /* bad args / cap */
    CHECK_EQ_I(triada_subghz_pwm_build(1u, 24u, 400u, d, 50u), 0u);
    CHECK_EQ_I(triada_subghz_pwm_build(1u, 24u, 400u, NULL, 80u), 0u);
    CHECK_EQ_I(triada_subghz_pwm_build(1u, 0u, 400u, d, 80u), 0u);
    CHECK_EQ_I(triada_subghz_pwm_build(1u, 33u, 400u, d, 80u), 0u);
    CHECK_EQ_I(triada_subghz_pwm_build(1u, 24u, 0u, d, 80u), 0u);
    CHECK_EQ_I(triada_subghz_pwm_build(1u, 24u, 2185u, d, 80u), 0u); /* 30*TE overflows */
    CHECK_EQ_I(triada_subghz_pwm_build(1u, 24u, 2184u, d, 80u), 51u);
    CHECK_EQ_I(d[2], 65520u); /* 30 * 2184 fits uint16_t */
}

static void test_analyze_roundtrip(void) {
    uint16_t d[512];
    triada_subghz_analysis_t a;

    /* exact single frame */
    size_t n = triada_subghz_pwm_build(0x95D5D4u, 24u, 400u, d, 512u);
    triada_subghz_analysis_init(&a);
    CHECK(triada_subghz_analyze(d, n, 0u, &a));
    CHECK(a.valid);
    CHECK(strcmp(a.protocol, "Princeton") == 0);
    CHECK_EQ_I(a.key, 0x95D5D4u);
    CHECK_EQ_I(a.bit_count, 24u);
    CHECK_EQ_I(a.te_us, 400u);
    CHECK_EQ_I(a.repeats, 1u);
    CHECK_EQ_I(a.pulses, n);
    CHECK_EQ_I(a.sync_ratio, 30u);
    CHECK(!a.inverted);

    /* same frame without the leading gap, starting at HIGH level */
    CHECK(triada_subghz_analyze(d + 1, n - 1u, 1u, &a));
    CHECK(a.valid && a.key == 0x95D5D4u && a.bit_count == 24u);
    CHECK_EQ_I(a.repeats, 1u);
    CHECK(!a.inverted);

    /* 12-bit PWM with a leading-zero key -> not Princeton */
    n = triada_subghz_pwm_build(0x04D2u, 12u, 250u, d, 512u);
    CHECK(triada_subghz_analyze(d, n, 0u, &a));
    CHECK(a.valid);
    CHECK(strcmp(a.protocol, "PWM") == 0);
    CHECK_EQ_I(a.key, 0x04D2u);
    CHECK_EQ_I(a.bit_count, 12u);
    CHECK_EQ_I(a.te_us, 250u);
    CHECK_EQ_I(a.repeats, 1u);

    /* 32-bit frame */
    n = triada_subghz_pwm_build(0xDEADBEEFu, 32u, 300u, d, 512u);
    CHECK(triada_subghz_analyze(d, n, 0u, &a));
    CHECK(a.valid && strcmp(a.protocol, "PWM") == 0);
    CHECK_EQ_I(a.key, 0xDEADBEEFu);
    CHECK_EQ_I(a.bit_count, 32u);
    CHECK_EQ_I(a.te_us, 300u);

    /* three repeats with leading idle gap and a trailing partial frame */
    uint32_t keys[3] = {0x95D5D4u, 0x95D5D4u, 0x95D5D4u};
    n = t_build_stream(d, 512u, keys, 3u, 24u, 400u, 0, 18520u, 1);
    CHECK(n > 0u);
    CHECK(triada_subghz_analyze(d, n, 0u, &a));
    CHECK(a.valid && strcmp(a.protocol, "Princeton") == 0);
    CHECK_EQ_I(a.key, 0x95D5D4u);
    CHECK_EQ_I(a.bit_count, 24u);
    CHECK_EQ_I(a.repeats, 3u);
    CHECK_EQ_I(a.te_us, 400u);
    CHECK_EQ_I(a.sync_ratio, 30u);
    CHECK_EQ_I(a.pulses, n);

    /* +-15% jitter, two repeats, non-pilot junk tail */
    g_rng = 0x12345u;
    n = t_build_stream(d, 512u, keys, 2u, 24u, 400u, 15, 9000u, 2);
    CHECK(n > 0u);
    CHECK(triada_subghz_analyze(d, n, 0u, &a));
    CHECK(a.valid && strcmp(a.protocol, "Princeton") == 0);
    CHECK_EQ_I(a.key, 0x95D5D4u);
    CHECK_EQ_I(a.bit_count, 24u);
    CHECK_EQ_I(a.repeats, 2u);

    /* 12-bit repeated frames keep working through merging */
    uint32_t keys12[2] = {0x04D2u, 0x04D2u};
    n = t_build_stream(d, 512u, keys12, 2u, 12u, 350u, 0, 12000u, 2);
    CHECK(triada_subghz_analyze(d, n, 0u, &a));
    CHECK(a.valid && strcmp(a.protocol, "PWM") == 0);
    CHECK_EQ_I(a.key, 0x04D2u);
    CHECK_EQ_I(a.bit_count, 12u);
    CHECK_EQ_I(a.repeats, 2u);
}

static void test_analyze_inverted(void) {
    uint16_t d[512];
    triada_subghz_analysis_t a;

    /* marks/spaces swapped: plain polarity finds nothing, the inverted
     * decode recovers the key and flags inverted */
    uint32_t keys[2] = {0x95D5D4u, 0x95D5D4u};
    size_t n = t_build_inverted(d, 512u, keys, 2u, 24u, 400u, 12000u);
    CHECK(n > 0u);
    CHECK(triada_subghz_analyze(d, n, 0u, &a));
    CHECK(a.valid);
    CHECK(a.inverted);
    /* pilot ratio of the swapped frame is TE/TE, so not "Princeton" */
    CHECK(strcmp(a.protocol, "PWM") == 0);
    CHECK_EQ_I(a.key, 0x95D5D4u);
    CHECK_EQ_I(a.bit_count, 24u);
    CHECK_EQ_I(a.repeats, 2u);
    CHECK_EQ_I(a.te_us, 400u);
    CHECK_EQ_I(a.pulses, n);

    /* single inverted frame ending on a plain HIGH pulse (with the leading
     * idle LOW gap every real capture starts with) */
    n = t_build_inverted(d, 512u, keys, 1u, 24u, 400u, 8000u);
    CHECK(triada_subghz_analyze(d, n, 0u, &a));
    CHECK(a.valid && a.inverted && a.key == 0x95D5D4u);
    CHECK_EQ_I(a.repeats, 1u);
}

static void test_analyze_garbage(void) {
    uint16_t d[64];
    triada_subghz_analysis_t a;

    triada_subghz_analysis_init(&a);
    CHECK(!a.valid);
    CHECK(strcmp(a.protocol, "Unknown") == 0);
    CHECK_EQ_I(a.pulses, 0u);

    /* NULL / empty / NULL out */
    CHECK(!triada_subghz_analyze(NULL, 10u, 0u, &a));
    CHECK(!a.valid && strcmp(a.protocol, "Unknown") == 0 && a.pulses == 0u);
    CHECK(!triada_subghz_analyze(d, 0u, 0u, &a));
    CHECK(!a.valid && a.pulses == 0u);
    CHECK(!triada_subghz_analyze(NULL, 0u, 0u, NULL));
    CHECK(!triada_subghz_analyze(d, 4u, 0u, NULL));
    triada_subghz_analysis_init(NULL); /* must not crash */

    /* random-ish garbage never decodes */
    uint16_t g[] = {0u, 65535u, 1u, 0u, 7u, 3u, 60000u, 5u};
    CHECK(!triada_subghz_analyze(g, 8u, 1u, &a));
    CHECK(!a.valid && strcmp(a.protocol, "Unknown") == 0 && a.pulses == 8u);

    /* single duration */
    uint16_t one[] = {400u};
    CHECK(!triada_subghz_analyze(one, 1u, 1u, &a));
    CHECK(!a.valid && a.pulses == 1u);

    /* all-zero durations */
    uint16_t z[6] = {0u, 0u, 0u, 0u, 0u, 0u};
    CHECK(!triada_subghz_analyze(z, 6u, 0u, &a));
    CHECK(!a.valid && a.pulses == 6u);

    /* uniform alternating pulses: TE cluster exists but no pilot */
    for (size_t i = 0; i < 40u; i++) {
        d[i] = 500u;
    }
    CHECK(!triada_subghz_analyze(d, 40u, 0u, &a));
    CHECK(!a.valid && a.pulses == 40u);

    /* partial frame only: pilot + 3 pairs is below the minimum bit count */
    (void)triada_subghz_pwm_build(0x95D5D4u, 24u, 400u, d, 64u);
    CHECK(!triada_subghz_analyze(d, 9u, 0u, &a));
    CHECK(!a.valid && strcmp(a.protocol, "Unknown") == 0 && a.pulses == 9u);

    /* 65535-wide leading idle followed by nothing sensible */
    d[0] = 65535u;
    d[1] = 30000u;
    CHECK(!triada_subghz_analyze(d, 2u, 0u, &a));
    CHECK(!a.valid && a.pulses == 2u);
}

static void test_brute_engine(void) {
    fake_t f;
    triada_subghz_t dev;
    uint16_t expect[80];

    fake_setup(&f, &dev);
    t_install_hooks(&dev);
    f.status[0x35] = 0x13; /* MARCSTATE TX: replay succeeds */
    /* apply a non-default preset to prove brute keeps it */
    CHECK(triada_subghz_set_preset(&dev, TRIADA_SUBGHZ_PRESET_OOK_270_ASYNC));

    triada_subghz_brute_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.freq_hz = 433920000u;
    cfg.te_us = 400u;
    cfg.bits = 24u;
    cfg.start_key = 100u;
    cfg.end_key = 103u;
    cfg.repeats = 2u;

    /* invalid configs / dev */
    CHECK(!triada_subghz_brute_start(NULL, &cfg));
    CHECK(!triada_subghz_brute_start(&dev, NULL));
    cfg.bits = 0u;
    CHECK(!triada_subghz_brute_start(&dev, &cfg));
    cfg.bits = 33u;
    CHECK(!triada_subghz_brute_start(&dev, &cfg));
    cfg.bits = 24u;
    cfg.te_us = 0u;
    CHECK(!triada_subghz_brute_start(&dev, &cfg));
    cfg.te_us = 4000u; /* 30 * 4000 > 65535 */
    CHECK(!triada_subghz_brute_start(&dev, &cfg));
    cfg.te_us = 400u;
    cfg.end_key = 99u; /* masked end < masked start */
    CHECK(!triada_subghz_brute_start(&dev, &cfg));
    cfg.end_key = 103u;
    cfg.freq_hz = 100000000u; /* out of tuning range */
    CHECK(!triada_subghz_brute_start(&dev, &cfg));
    cfg.freq_hz = 433920000u;
    CHECK(!triada_subghz_brute_step(&dev)); /* engine not started */
    CHECK(!triada_subghz_brute_running(&dev));
    CHECK(!triada_subghz_brute_running(NULL));
    CHECK_EQ_I(triada_subghz_brute_tried(NULL), 0u);
    CHECK_EQ_I(triada_subghz_brute_total(NULL), 0u);
    CHECK_EQ_I(triada_subghz_brute_current(NULL), 0u);

    /* multi-key run: exact transmitted frames and counters */
    CHECK(triada_subghz_brute_start(&dev, &cfg));
    CHECK(triada_subghz_brute_running(&dev));
    CHECK_EQ_I(triada_subghz_brute_total(&dev), 4u);
    CHECK_EQ_I(triada_subghz_brute_tried(&dev), 0u);
    CHECK_EQ_I(triada_subghz_brute_current(&dev), 100u);
    CHECK_EQ_I(f.regs[0x0D], 0x10); /* 433.92 MHz applied */
    CHECK_EQ_I(f.regs[0x0E], 0xB0);
    CHECK_EQ_I(f.regs[0x0F], 0x71);
    CHECK_EQ_I(f.regs[0x10], 0x67); /* Ook270 preset untouched */
    for (uint32_t k = 100u; k <= 102u; k++) {
        g_tx_last_len = 0;
        CHECK(triada_subghz_brute_step(&dev));
        CHECK(triada_subghz_brute_running(&dev));
        CHECK_EQ_I(triada_subghz_brute_tried(&dev), k - 100u + 1u);
        CHECK_EQ_I(triada_subghz_brute_current(&dev), k);
        size_t en = triada_subghz_pwm_build(k, 24u, 400u, expect, 80u);
        CHECK_EQ_I(g_tx_last_len, en);
        CHECK_EQ_I(g_tx_first_arg, 0u); /* frames start at LOW */
        CHECK_EQ_I(g_tx_repeats_arg, 2u);
        CHECK(memcmp(g_tx_last_durations, expect, en * sizeof(uint16_t)) == 0);
    }
    /* final key: transmitted, but the step reports no remaining keys */
    g_tx_last_len = 0;
    CHECK(!triada_subghz_brute_step(&dev));
    CHECK(!triada_subghz_brute_running(&dev));
    CHECK_EQ_I(triada_subghz_brute_tried(&dev), 4u);
    CHECK_EQ_I(triada_subghz_brute_current(&dev), 103u);
    size_t en = triada_subghz_pwm_build(103u, 24u, 400u, expect, 80u);
    CHECK_EQ_I(g_tx_last_len, en);
    CHECK(memcmp(g_tx_last_durations, expect, en * sizeof(uint16_t)) == 0);
    CHECK(!triada_subghz_brute_step(&dev)); /* engine stopped */
    CHECK_EQ_I(triada_subghz_brute_tried(&dev), 4u);

    /* single-key range */
    cfg.start_key = 0x123456u;
    cfg.end_key = 0x123456u;
    cfg.repeats = 1u;
    CHECK(triada_subghz_brute_start(&dev, &cfg));
    CHECK_EQ_I(triada_subghz_brute_total(&dev), 1u);
    CHECK(triada_subghz_brute_running(&dev));
    CHECK(!triada_subghz_brute_step(&dev));
    CHECK_EQ_I(triada_subghz_brute_tried(&dev), 1u);
    CHECK_EQ_I(triada_subghz_brute_current(&dev), 0x123456u);
    CHECK(!triada_subghz_brute_running(&dev));

    /* repeats clamped into 1..10 */
    cfg.start_key = 5u;
    cfg.end_key = 5u;
    cfg.repeats = 0u;
    CHECK(triada_subghz_brute_start(&dev, &cfg));
    (void)triada_subghz_brute_step(&dev);
    CHECK_EQ_I(g_tx_repeats_arg, 1u);
    cfg.repeats = 50u;
    CHECK(triada_subghz_brute_start(&dev, &cfg));
    (void)triada_subghz_brute_step(&dev);
    CHECK_EQ_I(g_tx_repeats_arg, 10u);

    /* key masking across the whole 8-bit range */
    cfg.bits = 8u;
    cfg.start_key = 0x1F0u;
    cfg.end_key = 0x1FFu;
    cfg.repeats = 1u;
    CHECK(triada_subghz_brute_start(&dev, &cfg));
    CHECK_EQ_I(triada_subghz_brute_total(&dev), 16u);
    for (int i = 0; i < 15; i++) {
        CHECK(triada_subghz_brute_step(&dev));
    }
    CHECK(!triada_subghz_brute_step(&dev));
    CHECK_EQ_I(triada_subghz_brute_tried(&dev), 16u);
    CHECK_EQ_I(triada_subghz_brute_current(&dev), 0xFFu); /* masked */
    en = triada_subghz_pwm_build(0xFFu, 8u, 400u, expect, 80u);
    CHECK_EQ_I(g_tx_last_len, en);
    CHECK(memcmp(g_tx_last_durations, expect, en * sizeof(uint16_t)) == 0);

    /* 32-bit full range: total capped at the uint32 maximum */
    cfg.bits = 32u;
    cfg.start_key = 0u;
    cfg.end_key = 0xFFFFFFFFu;
    CHECK(triada_subghz_brute_start(&dev, &cfg));
    CHECK_EQ_I(triada_subghz_brute_total(&dev), 0xFFFFFFFFu);
    triada_subghz_brute_stop(&dev);

    /* stop mid-run keeps counters readable; restart resets them */
    cfg.bits = 24u;
    cfg.start_key = 0u;
    cfg.end_key = 9u;
    cfg.repeats = 1u;
    CHECK(triada_subghz_brute_start(&dev, &cfg));
    for (int i = 0; i < 3; i++) {
        CHECK(triada_subghz_brute_step(&dev));
    }
    CHECK_EQ_I(triada_subghz_brute_tried(&dev), 3u);
    triada_subghz_brute_stop(&dev);
    CHECK(!triada_subghz_brute_running(&dev));
    CHECK_EQ_I(triada_subghz_brute_tried(&dev), 3u);
    CHECK(!triada_subghz_brute_step(&dev)); /* stopped engine refuses steps */
    CHECK(triada_subghz_brute_start(&dev, &cfg));
    CHECK_EQ_I(triada_subghz_brute_tried(&dev), 0u);
    CHECK_EQ_I(triada_subghz_brute_current(&dev), 0u);
    CHECK_EQ_I(triada_subghz_brute_total(&dev), 10u);
    triada_subghz_brute_stop(&dev);
    triada_subghz_brute_stop(&dev); /* double stop is safe */
    triada_subghz_brute_stop(NULL); /* NULL is safe */

    /* radio never reaches TX: keys keep advancing but nothing counts */
    f.status[0x35] = 0x01;
    cfg.start_key = 20u;
    cfg.end_key = 22u;
    CHECK(triada_subghz_brute_start(&dev, &cfg));
    CHECK(triada_subghz_brute_step(&dev)); /* attempted, TX failed */
    CHECK_EQ_I(triada_subghz_brute_tried(&dev), 0u);
    CHECK_EQ_I(triada_subghz_brute_current(&dev), 20u);
    CHECK(triada_subghz_brute_step(&dev));
    CHECK(!triada_subghz_brute_step(&dev)); /* end key reached */
    CHECK(!triada_subghz_brute_running(&dev));
    CHECK_EQ_I(triada_subghz_brute_tried(&dev), 0u);
    CHECK_EQ_I(triada_subghz_brute_current(&dev), 20u);
    f.status[0x35] = 0x13;
}

/* ------------------------------------------------------------------ */
/* Static protocol pack: CAME / Nice FLO / GateTX / Linear              */
/* ------------------------------------------------------------------ */

typedef struct {
    uint16_t d[2048];
    size_t n;
    uint8_t first_level;
    uint8_t last_level;
    bool has;
} t_stream_t;

/* Append one frame (built in replay convention: index 0 = LOW) to an on-air
 * stream, merging adjacent same-level durations like a real capture does. */
static void t_stream_append(t_stream_t* s, const uint16_t* frame, size_t fn) {
    for (size_t i = 0; i < fn; i++) {
        uint8_t lvl = (uint8_t)(i & 1u);
        if (!s->has) {
            s->has = true;
            s->first_level = lvl;
            s->last_level = lvl;
            s->d[s->n++] = frame[i];
        } else if (lvl == s->last_level) {
            uint32_t sum = (uint32_t)s->d[s->n - 1u] + frame[i];
            s->d[s->n - 1u] = (uint16_t)(sum > 65535u ? 65535u : sum);
        } else {
            s->d[s->n++] = frame[i];
            s->last_level = lvl;
        }
    }
}

/* Deterministic +-pct jitter (alternating sign) on a duration list copy. */
static void t_pack_jitter(uint16_t* dst, const uint16_t* src, size_t n, uint32_t pct) {
    for (size_t i = 0; i < n; i++) {
        uint32_t v = src[i];
        uint32_t delta = v * pct / 100u;
        if ((i & 1u) != 0u) {
            v = (v > delta) ? v - delta : 1u;
        } else {
            v = (v + delta > 65535u) ? 65535u : v + delta;
        }
        dst[i] = (uint16_t)v;
    }
}

static size_t t_build_named(triada_subghz_signal_t* sig, const char* proto, uint32_t key,
                            uint8_t bits, uint16_t* out, size_t cap) {
    triada_subghz_signal_init(sig);
    strcpy(sig->protocol, proto);
    sig->key = key;
    sig->bit = bits;
    sig->frequency = 433920000u;
    sig->raw = false;
    return triada_subghz_signal_build(sig, out, cap);
}

static void test_protocol_pack(void) {
    uint16_t frame[160];
    t_stream_t st;
    triada_subghz_analysis_t an;
    triada_subghz_signal_t sig;

    /* --- exact frame layouts (Flipper timings) --- */
    size_t n = t_build_named(&sig, "CAME", 0xABCu, 12u, frame, 160u);
    CHECK_EQ_I(n, 26u); /* 2 + 2*12 */
    CHECK_EQ_I(frame[0], 15040u); /* 47 * 320 */
    CHECK_EQ_I(frame[1], 320u);
    CHECK_EQ_I(frame[2], 640u); /* bit 1 (1010...): LOW long */
    CHECK_EQ_I(frame[3], 320u); /* HIGH short */

    n = t_build_named(&sig, "CAME", 0xABCDEFu, 24u, frame, 160u);
    CHECK_EQ_I(n, 50u);
    CHECK_EQ_I(frame[0], 24320u); /* 76 * 320 */
    CHECK_EQ_I(frame[1], 320u);

    n = t_build_named(&sig, "Nice FLO", 0x123u, 12u, frame, 160u);
    CHECK_EQ_I(n, 26u);
    CHECK_EQ_I(frame[0], 25200u); /* 36 * 700 */
    CHECK_EQ_I(frame[1], 700u);

    n = t_build_named(&sig, "GateTX", 0x1A2B3Cu, 24u, frame, 160u);
    CHECK_EQ_I(n, 50u);
    CHECK_EQ_I(frame[0], 17150u); /* 49 * 350 */
    CHECK_EQ_I(frame[1], 700u);   /* start bit = 2*TE */

    n = t_build_named(&sig, "Linear", 0x2AAu, 10u, frame, 160u);
    CHECK_EQ_I(n, 21u);
    CHECK_EQ_I(frame[0], 1u);     /* LOW prefix */
    CHECK_EQ_I(frame[1], 1500u);  /* bit 9 = 1 -> HIGH long */
    CHECK_EQ_I(frame[2], 500u);
    CHECK_EQ_I(frame[19], 500u);   /* bit 0 = 0 -> HIGH short */
    CHECK_EQ_I(frame[20], 22000u); /* 44 * 500 gap for bit 0 */

    /* --- analyze: 3 repeated frames with leading idle LOW --- */
    static const struct {
        const char* proto;
        uint32_t key;
        uint8_t bits;
        uint16_t te;
        bool linear;
    } cases[] = {
        {"CAME", 0xABCu, 12u, 320u, false},
        {"CAME", 0xABCDEFu, 24u, 320u, false},
        {"CAME", 0x000u, 12u, 320u, false},
        {"Nice FLO", 0x345u, 12u, 700u, false},
        {"Nice FLO", 0x9ABCDEu, 24u, 700u, false},
        {"GateTX", 0x1A2B3Cu, 24u, 350u, false},
        {"GateTX", 0x000000u, 24u, 350u, false},
        {"Linear", 0x2AAu, 10u, 500u, true},
        {"Linear", 0x155u, 10u, 500u, true},
    };
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        n = t_build_named(&sig, cases[c].proto, cases[c].key, cases[c].bits, frame, 160u);
        CHECK(n > 0u);
        memset(&st, 0, sizeof(st));
        uint16_t idle = 30000u;
        t_stream_append(&st, &idle, 1u); /* leading idle, level 0 -> adjust below */
        st.first_level = 0u;
        st.d[0] = idle;
        st.last_level = 0u;
        for (int r = 0; r < 3; r++) {
            t_stream_append(&st, frame, n);
        }
        triada_subghz_analyze(st.d, st.n, st.first_level, &an);
        CHECK(an.valid);
        CHECK(strcmp(an.protocol, cases[c].proto) == 0);
        CHECK_EQ_I(an.key, cases[c].key);
        CHECK_EQ_I(an.bit_count, cases[c].bits);
        CHECK_EQ_I(an.repeats, 3u);
        CHECK(an.te_us >= cases[c].te * 95u / 100u && an.te_us <= cases[c].te * 105u / 100u);
        CHECK(!an.inverted);

        /* jittered copy (+-10%) still decodes to the same key/protocol */
        uint16_t jit[2048];
        t_pack_jitter(jit, st.d, st.n, 10u);
        triada_subghz_analysis_init(&an);
        CHECK(triada_subghz_analyze(jit, st.n, st.first_level, &an));
        CHECK(strcmp(an.protocol, cases[c].proto) == 0);
        CHECK_EQ_I(an.key, cases[c].key);
        CHECK_EQ_I(an.bit_count, cases[c].bits);

        /* single frame (merged header + trailing partial junk) still decodes */
        memset(&st, 0, sizeof(st));
        t_stream_append(&st, &idle, 1u);
        st.first_level = 0u;
        st.d[0] = 50000u; /* RX started long before the frame */
        st.last_level = 0u;
        t_stream_append(&st, frame, n);
        uint16_t junk[2] = {170u, 900u};
        if (!cases[c].linear) {
            t_stream_append(&st, junk, 2u);
        }
        triada_subghz_analysis_init(&an);
        CHECK(triada_subghz_analyze(st.d, st.n, st.first_level, &an));
        CHECK(strcmp(an.protocol, cases[c].proto) == 0);
        CHECK_EQ_I(an.key, cases[c].key);
        CHECK_EQ_I(an.bit_count, cases[c].bits);
    }

    /* --- .sub parse / serialize round-trips --- */
    static const struct {
        const char* text;
        const char* proto;
        uint32_t key;
        uint8_t bits;
        uint16_t te;
        const char* key_line;
        bool has_te_line;
    } files[] = {
        {"Filetype: Flipper SubGhz Key File\nVersion: 1\nFrequency: 433920000\n"
         "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: CAME\nBit: 12\n"
         "Key: 00 00 00 00 00 00 0A BC\n",
         "CAME", 0xABCu, 12u, 320u, "Key: 00 00 00 00 00 00 0A BC", false},
        {"Filetype: Flipper SubGhz Key File\nVersion: 1\nFrequency: 433920000\n"
         "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: CAME\nBit: 24\n"
         "Key: 00 00 00 00 00 AB CD EF\n",
         "CAME", 0xABCDEFu, 24u, 320u, "Key: 00 00 00 00 00 AB CD EF", false},
        {"Filetype: Flipper SubGhz Key File\nVersion: 1\nFrequency: 433920000\n"
         "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: Nice FLO\nBit: 12\n"
         "Key: 00 00 00 00 00 00 05 A3\n",
         "Nice FLO", 0x5A3u, 12u, 700u, "Key: 00 00 00 00 00 00 05 A3", false},
        {"Filetype: Flipper SubGhz Key File\nVersion: 1\nFrequency: 315000000\n"
         "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: GateTX\nBit: 24\n"
         "Key: 00 00 00 00 00 1A 2B 3C\n",
         "GateTX", 0x1A2B3Cu, 24u, 350u, "Key: 00 00 00 00 00 1A 2B 3C", false},
        {"Filetype: Flipper SubGhz Key File\nVersion: 1\nFrequency: 433920000\n"
         "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: Linear\nBit: 10\n"
         "Key: 00 00 00 00 00 00 02 AA\n",
         "Linear", 0x2AAu, 10u, 500u, "Key: 00 00 00 00 00 00 02 AA", false},
    };
    for (size_t f = 0; f < sizeof(files) / sizeof(files[0]); f++) {
        triada_subghz_signal_t p;
        triada_subghz_signal_init(&p);
        CHECK(triada_subghz_sub_parse(files[f].text, strlen(files[f].text), &p));
        CHECK(!p.raw);
        CHECK(strcmp(p.protocol, files[f].proto) == 0);
        CHECK_EQ_I(p.key, files[f].key);
        CHECK_EQ_I(p.bit, files[f].bits);
        CHECK_EQ_I(p.te, files[f].te);

        char out[512];
        size_t w = triada_subghz_sub_serialize(&p, out, sizeof(out));
        CHECK(w > 0u);
        if (w > 0u) {
            CHECK(strstr(out, files[f].proto) != NULL);
            CHECK(strstr(out, files[f].key_line) != NULL);
            CHECK((strstr(out, "TE:") != NULL) == files[f].has_te_line);
            triada_subghz_signal_t p2;
            triada_subghz_signal_init(&p2);
            CHECK(triada_subghz_sub_parse(out, w, &p2));
            CHECK(strcmp(p2.protocol, files[f].proto) == 0);
            CHECK_EQ_I(p2.key, files[f].key);
            CHECK_EQ_I(p2.bit, files[f].bits);
            CHECK_EQ_I(p2.te, files[f].te);
            /* built frame of the reparsed signal equals the built frame of p */
            uint16_t a[160], b[160];
            size_t na = triada_subghz_signal_build(&p, a, 160u);
            size_t nb = triada_subghz_signal_build(&p2, b, 160u);
            CHECK_EQ_I(na, nb);
            CHECK(na > 0u && memcmp(a, b, na * sizeof(uint16_t)) == 0);
            triada_subghz_signal_free(&p2);
        }
        triada_subghz_signal_free(&p);
    }

    /* invalid bit counts for known protocols are rejected on parse */
    const char* bad_came = "Frequency: 433920000\nProtocol: CAME\nBit: 13\nKey: 00 00 00 00 00 00 00 01\n";
    const char* bad_gate = "Frequency: 433920000\nProtocol: GateTX\nBit: 12\nKey: 00 00 00 00 00 00 00 01\n";
    const char* bad_lin = "Frequency: 433920000\nProtocol: Linear\nBit: 12\nKey: 00 00 00 00 00 00 00 01\n";
    const char* bad_nice = "Frequency: 433920000\nProtocol: Nice FLO\nBit: 30\nKey: 00 00 00 00 00 00 00 01\n";
    triada_subghz_signal_init(&sig);
    CHECK(!triada_subghz_sub_parse(bad_came, strlen(bad_came), &sig));
    CHECK(!triada_subghz_sub_parse(bad_gate, strlen(bad_gate), &sig));
    CHECK(!triada_subghz_sub_parse(bad_lin, strlen(bad_lin), &sig));
    CHECK(!triada_subghz_sub_parse(bad_nice, strlen(bad_nice), &sig));

    /* signal_build: RAW copy, first_level=1 prefix, unsupported protocol */
    triada_subghz_signal_init(&sig);
    sig.raw = true;
    uint16_t raw_in[3] = {100u, 200u, 300u};
    sig.raw_data = raw_in;
    sig.raw_count = 3u;
    sig.raw_first_level = 0u;
    uint16_t out[8];
    CHECK_EQ_I(triada_subghz_signal_build(&sig, out, 8u), 3u);
    CHECK_EQ_I(out[0], 100u);
    sig.raw_first_level = 1u;
    CHECK_EQ_I(triada_subghz_signal_build(&sig, out, 8u), 4u);
    CHECK_EQ_I(out[0], 1u);
    CHECK_EQ_I(out[1], 100u);
    sig.raw_first_level = 0u;
    CHECK_EQ_I(triada_subghz_signal_build(&sig, out, 2u), 0u); /* cap too small */
    sig.raw_data = NULL;
    sig.raw_count = 0u;

    triada_subghz_signal_init(&sig);
    strcpy(sig.protocol, "Kaseikyo");
    sig.bit = 48u;
    sig.key = 1u;
    CHECK_EQ_I(triada_subghz_signal_build(&sig, out, 8u), 0u);
    strcpy(sig.protocol, "Princeton");
    sig.bit = 24u;
    sig.te = 390u;
    CHECK_EQ_I(triada_subghz_signal_build(&sig, out, 8u), 0u); /* cap too small */
    CHECK_EQ_I(triada_subghz_signal_build(&sig, frame, 160u), 51u); /* 1 + 48 + 2 */
}

/* ------------------------------------------------------------------ */

/* Real CC1101 captures contain narrow glitch spikes (50..150 us) in the idle
 * gaps and between frames. The TE search must cluster HIGH widths instead of
 * anchoring on the single shortest pulse, and the 2T recognisers must check
 * the measured long:short ratio (Doitrand-like 1:2.75 codes are not CAME). */
static void test_protocol_pack_glitches(void) {
    uint16_t frame[160];
    t_stream_t st;
    triada_subghz_analysis_t an;
    triada_subghz_signal_t sig;

    static const struct {
        const char* proto;
        uint32_t key;
        uint8_t bits;
    } cases[] = {
        {"CAME", 0xABCDEFu, 24u},
        {"Nice FLO", 0x9ABCDEu, 24u},
        {"GateTX", 0x1A2B3Cu, 24u},
        {"Linear", 0x2AAu, 10u},
    };
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        size_t n = t_build_named(&sig, cases[c].proto, cases[c].key, cases[c].bits, frame, 160u);
        CHECK(n > 0u);

        /* leading idle + glitch pair + 3 frames */
        memset(&st, 0, sizeof(st));
        st.has = true;
        st.first_level = 0u;
        st.last_level = 0u;
        st.d[st.n++] = 65535u; /* idle LOW */
        st.d[st.n++] = 65u;    /* glitch HIGH */
        st.d[st.n++] = 70u;    /* glitch LOW */
        for (int r = 0; r < 3; r++) {
            t_stream_append(&st, frame, n);
        }
        triada_subghz_analysis_init(&an);
        CHECK(triada_subghz_analyze(st.d, st.n, st.first_level, &an));
        CHECK(strcmp(an.protocol, cases[c].proto) == 0);
        CHECK_EQ_I(an.key, cases[c].key);
        CHECK_EQ_I(an.bit_count, cases[c].bits);
        CHECK_EQ_I(an.repeats, 3u);

        /* glitch between frame 0 and frame 1 (inside the inter-frame gap) */
        memset(&st, 0, sizeof(st));
        st.has = true;
        st.first_level = 0u;
        st.last_level = 0u;
        st.d[st.n++] = 40000u; /* idle LOW */
        t_stream_append(&st, frame, n);
        {
            uint8_t lvl = (uint8_t)(st.last_level ^ 1u);
            st.d[st.n++] = 60u; /* spike on the alternate level */
            st.last_level = lvl;
            lvl ^= 1u;
            st.d[st.n++] = 60u; /* return to the original level */
            st.last_level = lvl;
        }
        t_stream_append(&st, frame, n);
        triada_subghz_analysis_init(&an);
        CHECK(triada_subghz_analyze(st.d, st.n, st.first_level, &an));
        CHECK(strcmp(an.protocol, cases[c].proto) == 0);
        CHECK_EQ_I(an.key, cases[c].key);
        CHECK_EQ_I(an.repeats, 2u);
    }

    /* 1:2.75 code (400/1100) with a CAME-shaped header: must not be labelled
     * as one of the 1:2 static protocols just because a mid TE fits both
     * bands. */
    {
        memset(&st, 0, sizeof(st));
        st.has = true;
        st.first_level = 0u;
        st.last_level = 1u;
        st.d[st.n++] = 30000u; /* header LOW */
        st.d[st.n++] = 400u;   /* start HIGH */
        for (int i = 0; i < 24; i++) {
            st.d[st.n++] = 400u;  /* LOW short (bit 0) */
            st.d[st.n++] = 1100u; /* HIGH long  (bit 0) */
        }
        st.last_level = 1u;
        st.d[st.n++] = 30000u; /* trailing gap LOW */
        triada_subghz_analysis_init(&an);
        bool ok = triada_subghz_analyze(st.d, st.n, st.first_level, &an);
        if (ok) {
            CHECK(strcmp(an.protocol, "CAME") != 0 && strcmp(an.protocol, "Nice FLO") != 0 &&
                  strcmp(an.protocol, "GateTX") != 0);
        }
    }
}

int main(void) {
    test_probe_version();
    test_freq_math();
    test_band_preset_setup();
    test_rssi_conversion();
    test_spectrum_scan();
    test_capture_ring();
    test_record_lifecycle();
    test_replay_plan();
    test_replay_lifecycle();
    test_princeton_roundtrip();
    test_raw_roundtrip();
    test_pwm_build();
    test_analyze_roundtrip();
    test_analyze_inverted();
    test_analyze_garbage();
    test_brute_engine();
    test_protocol_pack();
    test_protocol_pack_glitches();

    printf("triada_subghz core tests: %d checks, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
