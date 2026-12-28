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

    /* long run splits into 65535 chunks once at least one entry exists
     * (a leading run saturates instead, see the test above) */
    triada_subghz_rec_reset(&dev);
    triada_subghz_rec_feed(&dev, 0u, 100u);
    triada_subghz_rec_feed(&dev, 1u, 200u);
    triada_subghz_rec_feed(&dev, 0u, 130000u);
    triada_subghz_rec_feed(&dev, 1u, 100u);
    CHECK_EQ_I(triada_subghz_rec_drain(&dev, d, 64), 4u);
    CHECK_EQ_I(d[0], 100u);
    CHECK_EQ_I(d[1], 200u);
    CHECK_EQ_I(d[2], 65535u);
    CHECK_EQ_I(d[3], 64465u);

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
    strcpy(inv.protocol, "CAME");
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

    printf("triada_subghz core tests: %d checks, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
