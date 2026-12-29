/* triada_subghz_core.c - CC1101 register driver, presets, RSSI spectrum,
 * raw OOK capture ring and Flipper .sub parse/serialize.
 *
 * Pure C11: only the include list below, no ESP-IDF headers, so this file
 * is compiled both by the firmware and by the host tests (tests/triada_subghz).
 */

#include "triada_subghz.h"
#include "triada_subghz_internal.h"

#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* CC1101 register map (matches the CC1101 datasheet / Flipper header)  */
/* ------------------------------------------------------------------ */

#define CC_IOCFG2 0x00u
#define CC_IOCFG1 0x01u
#define CC_IOCFG0 0x02u
#define CC_FIFOTHR 0x03u
#define CC_SYNC1 0x04u
#define CC_SYNC0 0x05u
#define CC_PKTLEN 0x06u
#define CC_PKTCTRL1 0x07u
#define CC_PKTCTRL0 0x08u
#define CC_ADDR 0x09u
#define CC_CHANNR 0x0Au
#define CC_FSCTRL1 0x0Bu
#define CC_FSCTRL0 0x0Cu
#define CC_FREQ2 0x0Du
#define CC_FREQ1 0x0Eu
#define CC_FREQ0 0x0Fu
#define CC_MDMCFG4 0x10u
#define CC_MDMCFG3 0x11u
#define CC_MDMCFG2 0x12u
#define CC_MDMCFG1 0x13u
#define CC_MDMCFG0 0x14u
#define CC_DEVIATN 0x15u
#define CC_MCSM2 0x16u
#define CC_MCSM1 0x17u
#define CC_MCSM0 0x18u
#define CC_FOCCFG 0x19u
#define CC_BSCFG 0x1Au
#define CC_AGCCTRL2 0x1Bu
#define CC_AGCCTRL1 0x1Cu
#define CC_AGCCTRL0 0x1Du
#define CC_WOREVT1 0x1Eu
#define CC_WOREVT0 0x1Fu
#define CC_WORCTRL 0x20u
#define CC_FREND1 0x21u
#define CC_FREND0 0x22u

/* Status registers: read with the read-burst header (0xC0 | addr). */
#define CC_PARTNUM 0x30u
#define CC_VERSION 0x31u
#define CC_RSSI 0x34u
#define CC_MARCSTATE 0x35u
#define CC_RXBYTES 0x3Bu

/* PATABLE is written as an 8-byte burst. */
#define CC_PATABLE 0x3Eu

/* Strobes (1-byte SPI header, no data byte). */
#define CC_SRES 0x30u
#define CC_SCAL 0x33u
#define CC_SRX 0x34u
#define CC_STX 0x35u
#define CC_SIDLE 0x36u
#define CC_SFRX 0x3Au
#define CC_SFTX 0x3Bu

/* MARCSTATE values used for RX/TX entry polling. */
#define CC_MARC_IDLE 0x01u
#define CC_MARC_CAL 0x06u /* calibrating */
#define CC_MARC_RX 0x0Du
#define CC_MARC_TX 0x13u

/* SPI header bits. */
#define CC_HDR_BURST 0x40u
#define CC_HDR_READ 0x80u
#define CC_HDR_STATUS (CC_HDR_READ | CC_HDR_BURST) /* 0xC0 */

/* ------------------------------------------------------------------ */
/* Register presets (Flipper Ook270/Ook650 async OOK, verbatim values)  */
/* ------------------------------------------------------------------ */

/* PA table used by both OOK presets: PATABLE[1] = 0xC0 (max power),
 * selected by FREND0.PA_POWER = 1 (see FREND0 = 0x11 in the tables). */
static const uint8_t sg_patable_ook[8] = {0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

/* {addr, value} pairs terminated by a {0, 0} entry, followed (in the
 * Flipper custom-preset layout) by nothing; the PA table is written
 * separately from sg_patable_ook. */
static const uint8_t sg_preset_ook270[] = {
    CC_IOCFG0, 0x0D, /* GDO0: async serial data output (RX) / input (TX) */
    CC_FIFOTHR, 0x47, /* ADC_RETENTION; FIFO TX=33 RX=32 */
    CC_PKTCTRL0, 0x32, /* ASK/OOK, asynchronous, infinite length, no whitening */
    CC_FSCTRL1, 0x06, /* IF = 26 MHz / 2^10 * 6 = 152.34375 kHz */
    CC_MDMCFG0, 0x00, /* channel spacing 25 kHz */
    CC_MDMCFG1, 0x00,
    CC_MDMCFG2, 0x30, /* ASK/OOK format, no preamble/sync word */
    CC_MDMCFG3, 0x32, /* data rate 3.79372 kBaud */
    CC_MDMCFG4, 0x67, /* RX filter BW 270.833333 kHz */
    CC_MCSM0, 0x18, /* autocal on idle->RX/TX, PO_TIMEOUT 64 cycles */
    CC_FOCCFG, 0x18,
    CC_AGCCTRL0, 0x40,
    CC_AGCCTRL1, 0x00,
    CC_AGCCTRL2, 0x03, /* MAGN_TARGET 24 dB */
    CC_WORCTRL, 0xFB,
    CC_FREND0, 0x11, /* PA_POWER = 1 -> PATABLE[1] */
    CC_FREND1, 0xB6,
    0x00, 0x00, /* terminator */
};

static const uint8_t sg_preset_ook650[] = {
    CC_IOCFG0, 0x0D,
    CC_FIFOTHR, 0x07,
    CC_PKTCTRL0, 0x32,
    CC_FSCTRL1, 0x06,
    CC_MDMCFG0, 0x00,
    CC_MDMCFG1, 0x00,
    CC_MDMCFG2, 0x30,
    CC_MDMCFG3, 0x32,
    CC_MDMCFG4, 0x17, /* RX filter BW 650 kHz */
    CC_MCSM0, 0x18,
    CC_FOCCFG, 0x18,
    CC_AGCCTRL0, 0x91,
    CC_AGCCTRL1, 0x00,
    CC_AGCCTRL2, 0x07, /* MAGN_TARGET 42 dB (required for BW > 100 kHz) */
    CC_WORCTRL, 0xFB,
    CC_FREND0, 0x11,
    CC_FREND1, 0xB6,
    0x00, 0x00,
};

typedef struct {
    uint32_t center_hz;
    uint32_t lo_hz;
    uint32_t hi_hz;
    const char* name;
} sg_band_info_t;

static const sg_band_info_t sg_bands[TRIADA_SUBGHZ_BAND_COUNT] = {
    /* TRIADA_SUBGHZ_BAND_315 */ {315000000u, 300000000u, 348000000u, "315 MHz"},
    /* TRIADA_SUBGHZ_BAND_433 */ {433920000u, 387000000u, 464000000u, "433.92 MHz"},
    /* TRIADA_SUBGHZ_BAND_868 */ {868300000u, 779000000u, 870000000u, "868.30 MHz"},
    /* TRIADA_SUBGHZ_BAND_915 */ {915000000u, 896000000u, 928000000u, "915 MHz"},
};

/* Tuning acceptance window for set_frequency/scan points. */
#define SG_FREQ_MIN_HZ 290000000u
#define SG_FREQ_MAX_HZ 930000000u

/* ------------------------------------------------------------------ */
/* Small helpers                                                        */
/* ------------------------------------------------------------------ */

static bool sg_valid(const triada_subghz_t* dev) {
    return dev != NULL && dev->spi_txrx != NULL;
}

static bool sg_ready(triada_subghz_t* dev) {
    return sg_valid(dev) && dev->ready;
}

static void sg_delay(triada_subghz_t* dev, uint32_t us) {
    if (dev->delay_us != NULL) {
        dev->delay_us(dev->ctx, us);
        return;
    }
    /* Rough busy-wait fallback when the transport has no delay callback.
     * Not timing accurate; transports should provide delay_us. */
    volatile uint32_t spins = us * 16u;
    while (spins-- != 0u) {
        /* nothing */
    }
}

static bool sg_lock(triada_subghz_t* dev) {
    return (dev->spi_lock == NULL) ? true : dev->spi_lock(dev->ctx);
}

static void sg_unlock(triada_subghz_t* dev) {
    if (dev->spi_unlock != NULL) {
        dev->spi_unlock(dev->ctx);
    }
}

/* All bus accessors below perform exactly one CS-framed transfer. */

static bool sg_write_reg(triada_subghz_t* dev, uint8_t addr, uint8_t val) {
    uint8_t tx[2];
    uint8_t rx[2];
    tx[0] = (uint8_t)(addr & 0x3Fu);
    tx[1] = val;
    return dev->spi_txrx(dev->ctx, tx, rx, 2);
}

static bool sg_write_burst(triada_subghz_t* dev, uint8_t addr, const uint8_t* data, size_t len) {
    uint8_t tx[16];
    uint8_t rx[16];
    size_t n = len + 1;
    if (n > sizeof(tx)) {
        return false;
    }
    tx[0] = (uint8_t)(CC_HDR_BURST | (addr & 0x3Fu));
    for (size_t i = 0; i < len; i++) {
        tx[i + 1] = data[i];
    }
    return dev->spi_txrx(dev->ctx, tx, rx, n);
}

static bool sg_read_reg(triada_subghz_t* dev, uint8_t addr, uint8_t* val) {
    uint8_t tx[2];
    uint8_t rx[2];
    tx[0] = (uint8_t)(CC_HDR_READ | (addr & 0x3Fu));
    tx[1] = 0x00;
    if (!dev->spi_txrx(dev->ctx, tx, rx, 2)) {
        return false;
    }
    *val = rx[1];
    return true;
}

/* Status registers must be read with the read-burst header; rx[0] is the
 * chip status byte, rx[1] the register value (see header docs). */
static bool sg_read_status(triada_subghz_t* dev, uint8_t addr, uint8_t* val) {
    uint8_t tx[2];
    uint8_t rx[2];
    tx[0] = (uint8_t)(CC_HDR_STATUS | (addr & 0x3Fu));
    tx[1] = 0x00;
    if (!dev->spi_txrx(dev->ctx, tx, rx, 2)) {
        return false;
    }
    *val = rx[1];
    return true;
}

static bool sg_strobe(triada_subghz_t* dev, uint8_t strobe) {
    uint8_t tx[1];
    uint8_t rx[1];
    tx[0] = strobe;
    return dev->spi_txrx(dev->ctx, tx, rx, 1);
}

/* Wait until MARCSTATE reaches `state`; returns false on SPI error or
 * timeout (including a stop in CAL, which means the chip stayed busy). */
static bool sg_wait_marc(triada_subghz_t* dev, uint8_t state, uint32_t tries, uint32_t step_us) {
    for (uint32_t i = 0; i < tries; i++) {
        uint8_t marc = 0;
        if (!sg_read_status(dev, CC_MARCSTATE, &marc)) {
            return false;
        }
        marc = (uint8_t)(marc & 0x1Fu);
        if (marc == state) {
            return true;
        }
        sg_delay(dev, step_us);
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Frequency math                                                       */
/* ------------------------------------------------------------------ */

uint32_t triada_subghz_freq_to_reg(uint32_t freq_hz) {
    /* FR = round(f * 2^16 / 26 MHz), 64-bit intermediate (f * 65536 overflows
     * 32 bits). Result fits in 24 bits for the supported range. */
    uint64_t num = (uint64_t)freq_hz * 65536u + ((uint64_t)TRIADA_SUBGHZ_XTAL_HZ / 2u);
    uint32_t reg = (uint32_t)(num / TRIADA_SUBGHZ_XTAL_HZ);
    return reg & 0x00FFFFFFu;
}

uint32_t triada_subghz_reg_to_freq(uint32_t reg) {
    uint64_t num = (uint64_t)(reg & 0x00FFFFFFu) * TRIADA_SUBGHZ_XTAL_HZ + 32768u;
    return (uint32_t)(num / 65536u);
}

void triada_subghz_reg_to_bytes(uint32_t reg, uint8_t out[3]) {
    if (out == NULL) {
        return;
    }
    out[0] = (uint8_t)((reg >> 16) & 0xFFu); /* FREQ2 */
    out[1] = (uint8_t)((reg >> 8) & 0xFFu);  /* FREQ1 */
    out[2] = (uint8_t)(reg & 0xFFu);         /* FREQ0 */
}

/* Write FREQ2/1/0 in one burst (caller holds the bus lock if any). */
static bool sg_write_freq_locked(triada_subghz_t* dev, uint32_t freq_hz) {
    uint8_t buf[4];
    buf[0] = (uint8_t)(CC_HDR_BURST | CC_FREQ2);
    triada_subghz_reg_to_bytes(triada_subghz_freq_to_reg(freq_hz), &buf[1]);
    return sg_write_burst(dev, CC_FREQ2, &buf[1], 3);
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                            */
/* ------------------------------------------------------------------ */

bool triada_subghz_init(triada_subghz_t* dev, const triada_subghz_transport_t* t) {
    (void)sg_read_reg; /* generic single-register read helper */
    if (dev == NULL || t == NULL || t->spi_txrx == NULL) {
        return false;
    }
    memset(dev, 0, sizeof(*dev));
    dev->ctx = t->ctx;
    dev->spi_txrx = t->spi_txrx;
    dev->delay_us = t->delay_us;
    dev->spi_lock = t->spi_lock;
    dev->spi_unlock = t->spi_unlock;
    dev->preset = TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC;
    dev->band = TRIADA_SUBGHZ_BAND_433;
    dev->freq_hz = triada_subghz_band_center_hz(TRIADA_SUBGHZ_BAND_433);
    dev->settle_us = 1000u;
    triada_subghz_rec_reset(dev);
    return true;
}

bool triada_subghz_probe(triada_subghz_t* dev) {
    if (!sg_valid(dev)) {
        return false;
    }
    (void)sg_strobe(dev, CC_SIDLE);
    uint8_t part = 0xFFu;
    uint8_t ver = 0xFFu;
    bool ok = sg_read_status(dev, CC_PARTNUM, &part) && sg_read_status(dev, CC_VERSION, &ver);
    dev->partnum = part;
    dev->version = ver;
    dev->ready = ok && ver != 0x00u && ver != 0xFFu;
    return dev->ready;
}

uint8_t triada_subghz_version(triada_subghz_t* dev) {
    if (!sg_valid(dev)) {
        return 0;
    }
    uint8_t ver = 0;
    if (!sg_read_status(dev, CC_VERSION, &ver)) {
        return 0;
    }
    dev->version = ver;
    return ver;
}

bool triada_subghz_reset(triada_subghz_t* dev) {
    if (!sg_valid(dev)) {
        return false;
    }
    bool ok = sg_strobe(dev, CC_SIDLE);
    sg_delay(dev, 100);
    ok = sg_strobe(dev, CC_SRES) && ok;
    sg_delay(dev, 2000); /* crystal restart + register reset */
    ok = triada_subghz_set_preset(dev, dev->preset) && ok;
    ok = sg_write_freq_locked(dev, dev->freq_hz) && ok;
    return ok;
}

void triada_subghz_diag(triada_subghz_t* dev, char* out, size_t cap) {
    if (out == NULL || cap == 0) {
        return;
    }
    out[0] = '\0';
    if (!sg_valid(dev)) {
        return;
    }
    uint8_t marc = 0;
    (void)sg_read_status(dev, CC_MARCSTATE, &marc);
    marc = (uint8_t)(marc & 0x1Fu);
    const char* state = (marc == CC_MARC_RX)    ? "RX"
                        : (marc == CC_MARC_TX)  ? "TX"
                        : (marc == CC_MARC_IDLE) ? "IDLE"
                                                 : "OTHER";
    int8_t rssi = 0;
    bool have_rssi = triada_subghz_read_rssi(dev, &rssi);
    /* One snprintf, pieces kept under cap by snprintf itself. */
    (void)snprintf(out, cap,
                   "CC1101 ver=0x%02X part=0x%02X freq=%luHz preset=%s state=%s%s",
                   (unsigned)dev->version, (unsigned)dev->partnum,
                   (unsigned long)dev->freq_hz, triada_subghz_preset_name(dev->preset), state,
                   have_rssi ? "" : " rssi=?");
    /* Append RSSI when available (kept separate to stay format-string safe). */
    if (have_rssi) {
        size_t len = strlen(out);
        (void)snprintf(out + len, cap - len, " rssi=%ddBm", (int)rssi);
    }
}

/* ------------------------------------------------------------------ */
/* Bands / presets / frequency                                          */
/* ------------------------------------------------------------------ */

uint32_t triada_subghz_band_center_hz(triada_subghz_band_t band) {
    if ((unsigned)band >= TRIADA_SUBGHZ_BAND_COUNT) {
        return 0;
    }
    return sg_bands[band].center_hz;
}

void triada_subghz_band_range_hz(triada_subghz_band_t band, uint32_t* lo_hz, uint32_t* hi_hz) {
    if (lo_hz == NULL || hi_hz == NULL || (unsigned)band >= TRIADA_SUBGHZ_BAND_COUNT) {
        return;
    }
    *lo_hz = sg_bands[band].lo_hz;
    *hi_hz = sg_bands[band].hi_hz;
}

const char* triada_subghz_band_name(triada_subghz_band_t band) {
    if ((unsigned)band >= TRIADA_SUBGHZ_BAND_COUNT) {
        return "?";
    }
    return sg_bands[band].name;
}

const char* triada_subghz_preset_name(triada_subghz_preset_t preset) {
    switch (preset) {
    case TRIADA_SUBGHZ_PRESET_OOK_270_ASYNC:
        return "FuriHalSubGhzPresetOok270Async";
    case TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC:
        return "FuriHalSubGhzPresetOok650Async";
    default:
        return "?";
    }
}

bool triada_subghz_preset_from_name(const char* name, triada_subghz_preset_t* out) {
    if (name == NULL || out == NULL) {
        return false;
    }
    if (strcmp(name, "FuriHalSubGhzPresetOok270Async") == 0 || strcmp(name, "AM270") == 0) {
        *out = TRIADA_SUBGHZ_PRESET_OOK_270_ASYNC;
        return true;
    }
    if (strcmp(name, "FuriHalSubGhzPresetOok650Async") == 0 || strcmp(name, "AM650") == 0) {
        *out = TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC;
        return true;
    }
    return false;
}

/* Load the preset register table + PA table. Caller holds the bus lock. */
static bool sg_apply_preset_locked(triada_subghz_t* dev) {
    const uint8_t* regs = (dev->preset == TRIADA_SUBGHZ_PRESET_OOK_270_ASYNC)
                              ? sg_preset_ook270
                              : sg_preset_ook650;
    bool ok = sg_strobe(dev, CC_SIDLE);
    for (size_t i = 0; regs[i] != 0x00u; i += 2) { /* Flipper layout: {addr,val}*, {0,0} */
        ok = sg_write_reg(dev, regs[i], regs[i + 1]) && ok;
    }
    ok = sg_write_burst(dev, CC_PATABLE, sg_patable_ook, 8) && ok;
    ok = sg_write_freq_locked(dev, dev->freq_hz) && ok;
    return ok;
}

bool triada_subghz_set_preset(triada_subghz_t* dev, triada_subghz_preset_t preset) {
    if (!sg_valid(dev) || (unsigned)preset >= TRIADA_SUBGHZ_PRESET_COUNT) {
        return false;
    }
    dev->preset = preset;
    if (!sg_lock(dev)) {
        return false;
    }
    bool ok = sg_apply_preset_locked(dev);
    sg_unlock(dev);
    return ok;
}

bool triada_subghz_set_band(triada_subghz_t* dev, triada_subghz_band_t band) {
    if (!sg_valid(dev) || (unsigned)band >= TRIADA_SUBGHZ_BAND_COUNT) {
        return false;
    }
    dev->band = band;
    dev->freq_hz = sg_bands[band].center_hz;
    if (!sg_lock(dev)) {
        return false;
    }
    bool ok = sg_apply_preset_locked(dev);
    sg_unlock(dev);
    return ok;
}

bool triada_subghz_set_frequency(triada_subghz_t* dev, uint32_t freq_hz) {
    if (!sg_valid(dev) || freq_hz < SG_FREQ_MIN_HZ || freq_hz > SG_FREQ_MAX_HZ) {
        return false;
    }
    dev->freq_hz = freq_hz;
    if (!sg_lock(dev)) {
        return false;
    }
    bool ok = sg_strobe(dev, CC_SIDLE);
    ok = sg_write_freq_locked(dev, freq_hz) && ok;
    sg_unlock(dev);
    return ok;
}

/* ------------------------------------------------------------------ */
/* RSSI / spectrum                                                      */
/* ------------------------------------------------------------------ */

int8_t triada_subghz_rssi_raw_to_dbm(uint8_t raw) {
    /* CC1101 datasheet, with LNA offset 74 dB. Integer division truncates
     * toward zero, matching the Flipper driver. The datasheet floor is
     * -138 dBm (raw 128..131), which does not fit int8_t: clamp to -128. */
    int32_t dec = (int32_t)raw;
    int32_t dbm = (dec >= 128) ? ((dec - 256) / 2) - 74 : (dec / 2) - 74;
    if (dbm < -128) {
        dbm = -128;
    }
    if (dbm > 127) {
        dbm = 127;
    }
    return (int8_t)dbm;
}

bool triada_subghz_read_rssi(triada_subghz_t* dev, int8_t* out_dbm) {
    if (!sg_valid(dev) || out_dbm == NULL) {
        return false;
    }
    uint8_t raw = 0;
    if (!sg_read_status(dev, CC_RSSI, &raw)) {
        return false;
    }
    *out_dbm = triada_subghz_rssi_raw_to_dbm(raw);
    return true;
}

/* One scan point: tune, enter RX, settle, read RSSI. Caller holds the lock
 * around the SPI part so frequency write + SRX stay atomic on the bus. */
static bool sg_scan_point(triada_subghz_t* dev, uint32_t freq_hz, int8_t* out_dbm) {
    bool ok;
    if (!sg_lock(dev)) {
        return false;
    }
    ok = sg_strobe(dev, CC_SIDLE);
    ok = sg_write_freq_locked(dev, freq_hz) && ok;
    ok = sg_strobe(dev, CC_SRX) && ok;
    sg_unlock(dev);
    if (!ok) {
        return false;
    }
    sg_delay(dev, (dev->settle_us != 0u) ? dev->settle_us : 1000u);
    uint8_t raw = 0;
    if (!sg_read_status(dev, CC_RSSI, &raw)) {
        return false;
    }
    *out_dbm = triada_subghz_rssi_raw_to_dbm(raw);
    return true;
}

size_t triada_subghz_spectrum_scan(triada_subghz_t* dev, uint32_t start_hz, uint32_t end_hz,
                                   uint32_t step_hz, int8_t* out_dbm, size_t max_points) {
    if (!sg_ready(dev) || out_dbm == NULL || max_points == 0u || step_hz == 0u ||
        end_hz < start_hz || start_hz < SG_FREQ_MIN_HZ || end_hz > SG_FREQ_MAX_HZ) {
        return 0;
    }
    uint64_t points = ((uint64_t)(end_hz - start_hz) / step_hz) + 1u;
    if (points > (uint64_t)max_points) {
        points = (uint64_t)max_points;
    }
    for (uint64_t i = 0; i < points; i++) {
        uint32_t f = start_hz + (uint32_t)((uint64_t)i * step_hz);
        if (!sg_scan_point(dev, f, &out_dbm[i])) {
            (void)sg_strobe(dev, CC_SIDLE);
            return (size_t)i;
        }
    }
    (void)sg_strobe(dev, CC_SIDLE);
    return (size_t)points;
}

/* ------------------------------------------------------------------ */
/* Momentum-style calibrated RSSI measurement (spectrum/spectrogram)    */
/* ------------------------------------------------------------------ */

bool triada_subghz_spec_configure(triada_subghz_t* dev, bool narrow_bw) {
    if (!sg_valid(dev)) {
        return false;
    }
    /* Base OOK650 register set, then the spectrogram overrides (same values
     * as Momentum's subghz_spectrogram_worker). */
    if (!triada_subghz_set_preset(dev, TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC)) {
        return false;
    }
    if (!sg_lock(dev)) {
        return false;
    }
    bool ok = sg_strobe(dev, CC_SIDLE);
    ok = sg_strobe(dev, CC_SFRX) && ok;
    ok = sg_strobe(dev, CC_SFTX) && ok;
    ok = sg_write_reg(dev, 0x02u /* IOCFG0 */, 0x2Fu /* CC1101IocfgHW */) && ok;
    ok = sg_write_reg(dev, CC_MDMCFG3, 0x7Fu) && ok;
    ok = sg_write_reg(dev, CC_AGCCTRL2, 0x07u) && ok;
    ok = sg_write_reg(dev, CC_AGCCTRL1, 0x08u) && ok;
    ok = sg_write_reg(dev, CC_AGCCTRL0, 0x30u) && ok;
    ok = sg_write_reg(dev, CC_MDMCFG4, narrow_bw ? 0xF7u : 0x17u) && ok;
    sg_unlock(dev);
    return ok;
}

bool triada_subghz_spec_measure(triada_subghz_t* dev, uint32_t freq_hz, int8_t* out_dbm,
                                uint32_t* actual_hz, uint32_t settle_us) {
    if (!sg_valid(dev) || out_dbm == NULL || freq_hz < SG_FREQ_MIN_HZ || freq_hz > SG_FREQ_MAX_HZ) {
        return false;
    }
    if (!sg_lock(dev)) {
        return false;
    }
    bool ok = sg_strobe(dev, CC_SIDLE);
    ok = sg_write_freq_locked(dev, freq_hz) && ok;
    ok = sg_strobe(dev, CC_SCAL) && ok; /* calibrate synthesizer for the new frequency */
    if (ok) {
        ok = sg_wait_marc(dev, CC_MARC_IDLE, 10000u, 2u);
    }
    if (ok) {
        ok = sg_strobe(dev, CC_SRX) && ok;
    }
    sg_unlock(dev);
    if (!ok) {
        return false;
    }
    sg_delay(dev, (settle_us != 0u) ? settle_us : 2000u);
    uint8_t raw = 0;
    if (!sg_read_status(dev, CC_RSSI, &raw)) {
        return false;
    }
    *out_dbm = triada_subghz_rssi_raw_to_dbm(raw);
    if (actual_hz != NULL) {
        *actual_hz = triada_subghz_reg_to_freq(triada_subghz_freq_to_reg(freq_hz));
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Record: capture ring (producer may run in ISR context)               */
/* ------------------------------------------------------------------ */

void triada_subghz_rec_reset(triada_subghz_t* dev) {
    if (dev == NULL) {
        return;
    }
    dev->rec_head = 0;
    dev->rec_tail = 0;
    dev->rec_overflow = false;
    dev->rec_run_active = false;
    dev->rec_run_level = 0;
    dev->rec_run_us = 0;
    dev->rec_pushed = false;
    dev->rec_first_level = 0;
    dev->recording = false;
}

static bool sg_rec_ring_push(triada_subghz_t* dev, uint16_t val) {
    uint32_t head = dev->rec_head;
    uint32_t tail = dev->rec_tail;
    if ((head - tail) >= TRIADA_SUBGHZ_REC_RING_CAP) {
        dev->rec_overflow = true;
        return false;
    }
    dev->rec_ring[head % TRIADA_SUBGHZ_REC_RING_CAP] = val;
    dev->rec_head = head + 1u;
    return true;
}

/* Push one finished run; the first entry saturates at 65535 us (leading
 * idle gap), later runs split into 65535 us chunks. */
static void sg_rec_push_run(triada_subghz_t* dev, uint32_t run_us, uint8_t run_level) {
    if (run_us == 0u) {
        return;
    }
    if (!dev->rec_pushed) {
        uint16_t val = (run_us > 65535u) ? 65535u : (uint16_t)run_us;
        if (sg_rec_ring_push(dev, val)) {
            dev->rec_first_level = (uint8_t)(run_level & 1u);
            dev->rec_pushed = true;
        }
        return;
    }
    while (run_us != 0u) {
        uint16_t val = (run_us > 65535u) ? 65535u : (uint16_t)run_us;
        if (!sg_rec_ring_push(dev, val)) {
            return; /* overflow sticky; keep the ring consistent */
        }
        run_us -= val;
    }
}

void triada_subghz_rec_feed(triada_subghz_t* dev, uint8_t level, uint32_t duration_us) {
    if (dev == NULL || duration_us == 0u || level > 1u) {
        return;
    }
    if (!dev->rec_run_active) {
        dev->rec_run_active = true;
        dev->rec_run_level = level;
        dev->rec_run_us = 0;
    }
    if (level != dev->rec_run_level) {
        sg_rec_push_run(dev, dev->rec_run_us, dev->rec_run_level);
        dev->rec_run_level = level;
        dev->rec_run_us = 0;
    }
    dev->rec_run_us += duration_us;
}

size_t triada_subghz_rec_drain(triada_subghz_t* dev, uint16_t* out, size_t max) {
    if (dev == NULL || out == NULL) {
        return 0;
    }
    size_t n = 0;
    while (n < max && dev->rec_tail != dev->rec_head) {
        out[n++] = dev->rec_ring[dev->rec_tail % TRIADA_SUBGHZ_REC_RING_CAP];
        dev->rec_tail++;
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* Record lifecycle                                                     */
/* ------------------------------------------------------------------ */

/* Tune + enter RX with the active preset. Caller holds the bus lock. */
static bool sg_rx_enter_locked(triada_subghz_t* dev, uint32_t freq_hz) {
    bool ok = sg_apply_preset_locked(dev);
    ok = sg_write_freq_locked(dev, freq_hz) && ok;
    ok = sg_strobe(dev, CC_SFRX) && ok;
    ok = sg_strobe(dev, CC_SRX) && ok;
    if (!ok) {
        return false;
    }
    /* Wait for the RX state (autocal runs on IDLE->RX; budget ~3 ms). */
    if (!sg_wait_marc(dev, CC_MARC_RX, 30u, 100u)) {
        (void)sg_strobe(dev, CC_SIDLE);
        return false;
    }
    return true;
}

bool triada_subghz_record_start(triada_subghz_t* dev, uint32_t freq_hz) {
    if (!sg_ready(dev) || freq_hz < SG_FREQ_MIN_HZ || freq_hz > SG_FREQ_MAX_HZ ||
        dev->esp_rx_start == NULL) {
        return false;
    }
    if (dev->recording) {
        triada_subghz_record_stop(dev);
    }
    triada_subghz_rec_reset(dev);
    if (!sg_lock(dev)) {
        return false;
    }
    bool ok = sg_rx_enter_locked(dev, freq_hz);
    sg_unlock(dev);
    if (!ok) {
        return false;
    }
    if (!dev->esp_rx_start(dev)) {
        (void)sg_lock(dev);
        (void)sg_strobe(dev, CC_SIDLE);
        sg_unlock(dev);
        return false;
    }
    dev->recording = true;
    return true;
}

size_t triada_subghz_record_poll(triada_subghz_t* dev, uint16_t* out, size_t max, bool* overflow) {
    size_t n = 0;
    if (sg_valid(dev) && out != NULL && dev->recording) {
        n = triada_subghz_rec_drain(dev, out, max);
        if (dev->esp_rx_poll != NULL) {
            dev->esp_rx_poll(dev); /* re-arm the RMT receive if it finished */
        }
    }
    if (overflow != NULL) {
        if (sg_valid(dev)) {
            *overflow = dev->rec_overflow;
            dev->rec_overflow = false;
        } else {
            *overflow = false;
        }
    }
    return n;
}

void triada_subghz_record_stop(triada_subghz_t* dev) {
    if (!sg_valid(dev)) {
        return;
    }
    if (dev->recording && dev->esp_rx_stop != NULL) {
        dev->esp_rx_stop(dev);
    }
    (void)sg_lock(dev);
    (void)sg_strobe(dev, CC_SIDLE);
    sg_unlock(dev);
    dev->recording = false;
}

/* ------------------------------------------------------------------ */
/* Replay                                                               */
/* ------------------------------------------------------------------ */

/* Tune + enter TX with the active preset. Caller holds the bus lock.
 * The caller must have claimed GDO0 for TX first (esp_tx_begin) so the pin
 * is driven low while the modulator is waiting for data. */
static bool sg_tx_enter_locked(triada_subghz_t* dev, uint32_t freq_hz) {
    bool ok = sg_apply_preset_locked(dev);
    ok = sg_write_freq_locked(dev, freq_hz) && ok;
    ok = sg_strobe(dev, CC_SFTX) && ok;
    ok = sg_strobe(dev, CC_STX) && ok;
    if (!ok) {
        return false;
    }
    if (!sg_wait_marc(dev, CC_MARC_TX, 30u, 100u)) {
        (void)sg_strobe(dev, CC_SIDLE);
        return false;
    }
    return true;
}

bool triada_subghz_replay(triada_subghz_t* dev, const uint16_t* durations_us, size_t count,
                          uint32_t freq_hz, uint8_t repeats) {
    if (!sg_ready(dev) || durations_us == NULL || count == 0u || repeats == 0u ||
        freq_hz < SG_FREQ_MIN_HZ || freq_hz > SG_FREQ_MAX_HZ || dev->esp_tx_begin == NULL ||
        dev->esp_tx_run == NULL) {
        return false;
    }
    /* Planner dry run: reject oversized requests before touching the radio. */
    size_t needed = triada_subghz_replay_plan(durations_us, count, 0u, repeats, NULL, 0);
    if (needed == 0u || needed > 65535u) {
        return false;
    }

    if (!dev->esp_tx_begin(dev)) {
        return false;
    }
    if (!sg_lock(dev)) {
        dev->esp_tx_end(dev);
        return false;
    }
    bool ok = sg_tx_enter_locked(dev, freq_hz);
    sg_unlock(dev);
    if (!ok) {
        dev->esp_tx_end(dev);
        return false;
    }
    ok = dev->esp_tx_run(dev, durations_us, count, 0u /* first level LOW */, repeats);
    (void)sg_lock(dev);
    (void)sg_strobe(dev, CC_SIDLE);
    sg_unlock(dev);
    dev->esp_tx_end(dev);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Replay planner                                                       */
/* ------------------------------------------------------------------ */

#define SG_PULSE_MAX_US 32767u /* RMT symbol duration field at 1 us resolution */

size_t triada_subghz_replay_plan(const uint16_t* durations_us, size_t count, uint8_t first_level,
                                 uint8_t repeats, triada_subghz_pulse_t* out, size_t max) {
    if (durations_us == NULL || count == 0u || repeats == 0u) {
        return 0;
    }
    /* Pass 1: pulse count per repeat (durations of 0 are skipped). */
    size_t per_repeat = 0;
    for (size_t i = 0; i < count; i++) {
        uint32_t d = durations_us[i];
        if (d == 0u) {
            continue;
        }
        per_repeat += (size_t)((d + (SG_PULSE_MAX_US - 1u)) / SG_PULSE_MAX_US);
    }
    if (per_repeat == 0u) {
        return 0;
    }
    if ((per_repeat & 1u) != 0u) {
        per_repeat += 1u; /* LOW pad keeps every RMT symbol word complete */
    }
    size_t needed = per_repeat * (size_t)repeats;
    if (out == NULL || max < needed) {
        return needed;
    }

    /* Pass 2: emit. */
    size_t n = 0;
    for (uint8_t r = 0; r < repeats; r++) {
        size_t emitted = 0;
        for (size_t i = 0; i < count; i++) {
            uint32_t d = durations_us[i];
            if (d == 0u) {
                continue;
            }
            uint8_t level = (uint8_t)((first_level + (uint8_t)(i & 1u)) & 1u);
            while (d != 0u) {
                uint16_t chunk = (d > SG_PULSE_MAX_US) ? (uint16_t)SG_PULSE_MAX_US : (uint16_t)d;
                out[n].level = level;
                out[n].duration_us = chunk;
                n++;
                emitted++;
                d -= chunk;
            }
        }
        if ((emitted & 1u) != 0u) { /* matches the pass-1 pad */
            out[n].level = 0u;
            out[n].duration_us = 1u;
            n++;
        }
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* Flipper .sub: signal helpers                                         */
/* ------------------------------------------------------------------ */

void triada_subghz_signal_init(triada_subghz_signal_t* sig) {
    if (sig == NULL) {
        return;
    }
    memset(sig, 0, sizeof(*sig));
    sig->preset = (uint8_t)TRIADA_SUBGHZ_PRESET_OOK_650_ASYNC;
    sig->te = 400u;
}

void triada_subghz_signal_free(triada_subghz_signal_t* sig) {
    if (sig == NULL) {
        return;
    }
    free(sig->raw_data);
    memset(sig, 0, sizeof(*sig));
}

/* ------------------------------------------------------------------ */
/* Flipper .sub: parser                                                 */
/* ------------------------------------------------------------------ */

typedef struct {
    bool raw_list;      /* RAW_Data section started */
    bool have_protocol;
    bool have_freq;
    bool have_te;
} sg_parse_state_t;

/* Fetch the next line (without trailing CR/LF). */
static bool sg_next_line(const char* text, size_t len, size_t* pos, const char** line,
                         size_t* line_len) {
    if (*pos >= len) {
        return false;
    }
    const char* start = text + *pos;
    const char* nl = (const char*)memchr(start, '\n', len - *pos);
    size_t l;
    if (nl != NULL) {
        l = (size_t)(nl - start);
        *pos += l + 1u;
    } else {
        l = len - *pos;
        *pos = len;
    }
    while (l > 0u && start[l - 1u] == '\r') {
        l--;
    }
    *line = start;
    *line_len = l;
    return true;
}

/* Match "Key : value" at the line start; returns the value span. */
static bool sg_key_match(const char* line, size_t n, const char* key, const char** val,
                         size_t* val_len) {
    size_t i = 0;
    while (i < n && (line[i] == ' ' || line[i] == '\t')) {
        i++;
    }
    size_t k = 0;
    while (key[k] != '\0') {
        if (i >= n || line[i] != key[k]) {
            return false;
        }
        i++;
        k++;
    }
    while (i < n && (line[i] == ' ' || line[i] == '\t')) {
        i++;
    }
    if (i >= n || line[i] != ':') {
        return false;
    }
    i++;
    while (i < n && (line[i] == ' ' || line[i] == '\t')) {
        i++;
    }
    *val = line + i;
    *val_len = n - i;
    return true;
}

/* Copy a whitespace-delimited token into dst (NUL-terminated). */
static void sg_token(const char* val, size_t n, char* dst, size_t cap) {
    size_t i = 0;
    size_t o = 0;
    while (i < n && (val[i] == ' ' || val[i] == '\t')) {
        i++;
    }
    while (i < n && val[i] != ' ' && val[i] != '\t' && o + 1u < cap) {
        dst[o++] = val[i++];
    }
    dst[o] = '\0';
}

static unsigned long sg_parse_ulong(const char* val, size_t n, bool* ok) {
    char buf[24];
    size_t i = 0;
    while (i < n && i + 1u < sizeof(buf) && val[i] >= '0' && val[i] <= '9') {
        buf[i] = val[i];
        i++;
    }
    buf[i] = '\0';
    if (i == 0u) {
        *ok = false;
        return 0;
    }
    *ok = true;
    return strtoul(buf, NULL, 10);
}

/* "Key: 00 00 00 00 00 95 D5 D4" (Flipper) or "Key: 95D5D4" (bare hex). */
static uint32_t sg_parse_key(const char* val, size_t n, bool* ok) {
    uint64_t acc = 0;
    unsigned digits = 0;
    size_t i = 0;
    while (i < n) {
        char c = val[i];
        if (c == ' ' || c == '\t') {
            i++;
            continue;
        }
        int v;
        if (c >= '0' && c <= '9') {
            v = c - '0';
        } else if (c >= 'A' && c <= 'F') {
            v = c - 'A' + 10;
        } else if (c >= 'a' && c <= 'f') {
            v = c - 'a' + 10;
        } else {
            break;
        }
        acc = (acc << 4) | (uint64_t)(unsigned)v;
        digits++;
        if (digits > 16u) {
            acc &= 0xFFFFFFFFFFFFFFFFu; /* keep the low 64 bits like Flipper */
            digits = 16u;
        }
        i++;
    }
    *ok = (digits != 0u);
    return (uint32_t)(acc & 0xFFFFFFFFu);
}

/* Append one RAW_Data value; grows sig->raw_data (doubling). */
static bool sg_raw_append(triada_subghz_signal_t* sig, long v) {
    if (v == 0) {
        return true; /* zero-length edges carry no information; skip */
    }
    if (sig->raw_count >= TRIADA_SUBGHZ_RAW_MAX) {
        return false;
    }
    long mag = (v < 0) ? -v : v;
    if (mag > 65535) {
        mag = 65535; /* uint16_t duration cap */
    }
    if (sig->raw_count == 0u) {
        sig->raw_first_level = (v < 0) ? 0u : 1u;
    }
    size_t new_count = sig->raw_count + 1u;
    uint16_t* grown = (uint16_t*)realloc(sig->raw_data, new_count * sizeof(uint16_t));
    if (grown == NULL) {
        return false;
    }
    sig->raw_data = grown;
    sig->raw_data[sig->raw_count] = (uint16_t)mag;
    sig->raw_count = new_count;
    return true;
}

/* Parse whitespace-separated signed integers; `colon_line` marks lines that
 * had a "RAW_Data:" key (vs. bare continuation lines). */
static bool sg_raw_parse_values(triada_subghz_signal_t* sig, const char* val, size_t n) {
    size_t i = 0;
    bool any = false;
    while (i < n) {
        while (i < n && (val[i] == ' ' || val[i] == '\t')) {
            i++;
        }
        if (i >= n) {
            break;
        }
        bool negative = false;
        if (val[i] == '-') {
            negative = true;
            i++;
        } else if (val[i] == '+') {
            i++;
        }
        if (i >= n || val[i] < '0' || val[i] > '9') {
            return any; /* stop at the first malformed token */
        }
        long v = 0;
        while (i < n && val[i] >= '0' && val[i] <= '9') {
            v = v * 10 + (val[i] - '0');
            if (v > 100000000) {
                v = 100000000; /* clamp far beyond the uint16 cap */
            }
            i++;
        }
        if (!sg_raw_append(sig, negative ? -v : v)) {
            return false;
        }
        any = true;
    }
    return true;
}

/* Does the line consist only of numbers/spaces (a bare continuation line)? */
static bool sg_is_numeric_line(const char* line, size_t n) {
    size_t i = 0;
    bool any = false;
    while (i < n) {
        char c = line[i];
        if (c == ' ' || c == '\t' || c == '\r') {
            i++;
            continue;
        }
        if ((c >= '0' && c <= '9') || c == '-' || c == '+') {
            any = true;
            i++;
            continue;
        }
        return false;
    }
    return any;
}

static bool sg_parse_line(const char* line, size_t n, triada_subghz_signal_t* sig,
                          sg_parse_state_t* st) {
    const char* val;
    size_t val_len;
    bool ok;

    if (sg_key_match(line, n, "Frequency", &val, &val_len)) {
        unsigned long f = sg_parse_ulong(val, val_len, &ok);
        if (ok && f != 0u) {
            sig->frequency = (uint32_t)f;
            st->have_freq = true;
        }
        return true;
    }
    if (sg_key_match(line, n, "Preset", &val, &val_len)) {
        char name[48];
        sg_token(val, val_len, name, sizeof(name));
        triada_subghz_preset_t p;
        if (triada_subghz_preset_from_name(name, &p)) {
            sig->preset = (uint8_t)p;
        }
        /* Unknown preset names (2FSK/Custom/...) keep the Ook650 default. */
        return true;
    }
    if (sg_key_match(line, n, "Protocol", &val, &val_len)) {
        /* Protocol names may contain spaces ("Nice FLO"): take the whole
         * trimmed value, not just the first token. */
        while (val_len > 0u && (*val == ' ' || *val == '\t')) {
            val++;
            val_len--;
        }
        while (val_len > 0u && (val[val_len - 1u] == ' ' || val[val_len - 1u] == '\t')) {
            val_len--;
        }
        if (val_len > 0u) {
            size_t copy = (val_len < sizeof(sig->protocol) - 1u) ? val_len : sizeof(sig->protocol) - 1u;
            memcpy(sig->protocol, val, copy);
            sig->protocol[copy] = '\0';
            st->have_protocol = true;
            sig->raw = (strcmp(sig->protocol, "RAW") == 0);
        }
        return true;
    }
    if (sg_key_match(line, n, "Bit", &val, &val_len)) {
        unsigned long b = sg_parse_ulong(val, val_len, &ok);
        if (ok && b > 255u) {
            b = 255u;
        }
        if (ok) {
            sig->bit = (uint8_t)b;
        }
        return true;
    }
    if (sg_key_match(line, n, "Key", &val, &val_len)) {
        sig->key = sg_parse_key(val, val_len, &ok);
        return true;
    }
    /* Flipper writes "TE:"; older captures may use "Te:". */
    if (sg_key_match(line, n, "TE", &val, &val_len) || sg_key_match(line, n, "Te", &val, &val_len)) {
        unsigned long te = sg_parse_ulong(val, val_len, &ok);
        if (ok && te > 65535u) {
            te = 65535u;
        }
        if (ok) {
            sig->te = (uint16_t)te;
            st->have_te = true;
        }
        return true;
    }
    if (sg_key_match(line, n, "RAW_Data", &val, &val_len)) {
        st->raw_list = true;
        return sg_raw_parse_values(sig, val, val_len);
    }
    /* Bare continuation line of a RAW_Data list (no key). */
    if (st->raw_list && !sg_key_match(line, n, "Filetype", &val, &val_len) &&
        sg_is_numeric_line(line, n)) {
        return sg_raw_parse_values(sig, line, n);
    }
    /* Filetype/Version/anything else: ignored. */
    return true;
}

bool triada_subghz_sub_parse(const char* text, size_t len, triada_subghz_signal_t* out) {
    if (text == NULL || out == NULL || len == 0u) {
        return false;
    }
    triada_subghz_signal_t sig;
    triada_subghz_signal_init(&sig);
    sg_parse_state_t st;
    memset(&st, 0, sizeof(st));

    size_t pos = 0;
    const char* line;
    size_t line_len;
    bool ok = true;
    while (ok && sg_next_line(text, len, &pos, &line, &line_len)) {
        if (line_len == 0u) {
            continue;
        }
        ok = sg_parse_line(line, line_len, &sig, &st);
    }

    if (!ok || !st.have_protocol || !st.have_freq || sig.frequency == 0u) {
        triada_subghz_signal_free(&sig);
        return false;
    }
    if (sig.raw) {
        if (sig.raw_count == 0u || sig.raw_data == NULL) {
            triada_subghz_signal_free(&sig);
            return false;
        }
    } else {
        sg_proto_id_t pid = sg_proto_by_name(sig.protocol);
        if (pid == SG_PROTO_PRINCETON) {
            if (sig.bit == 0u) {
                triada_subghz_signal_free(&sig);
                return false;
            }
            if (!st.have_te || sig.te == 0u) {
                sig.te = 400u; /* legacy Princeton default when TE is absent */
            }
        } else if (pid != SG_PROTO_UNKNOWN) {
            if (!sg_proto_bits_ok(pid, sig.bit)) {
                triada_subghz_signal_free(&sig);
                return false;
            }
            if (!st.have_te || sig.te == 0u) {
                sig.te = sg_proto_default_te(pid);
            }
        }
        /* Unknown key-file protocols keep their common fields; they parse
         * (so the browser can show them) but are not replayable. */
    }
    /* Replace the caller's previous content without leaking it. */
    triada_subghz_signal_free(out);
    *out = sig;
    return true;
}

/* ------------------------------------------------------------------ */
/* Flipper .sub: serializer                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    char* out;
    size_t cap;
    size_t pos;
    bool truncated;
} sg_sbuf_t;

static void sg_sputc(sg_sbuf_t* b, char c) {
    /* out == NULL (size pass): only count; out != NULL: write or mark truncated. */
    if (b->out != NULL) {
        if (b->pos + 1u < b->cap) {
            b->out[b->pos] = c;
        } else {
            b->truncated = true;
        }
    }
    b->pos++;
}

static void sg_sputs(sg_sbuf_t* b, const char* s) {
    while (*s != '\0') {
        sg_sputc(b, *s++);
    }
}

static void sg_sputu(sg_sbuf_t* b, unsigned long v) {
    char tmp[12];
    size_t i = 0;
    do {
        tmp[i++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && i < sizeof(tmp));
    while (i != 0u) {
        sg_sputc(b, tmp[--i]);
    }
}

static void sg_sputhex2(sg_sbuf_t* b, uint8_t v) {
    static const char hex[] = "0123456789ABCDEF";
    sg_sputc(b, hex[(v >> 4) & 0x0Fu]);
    sg_sputc(b, hex[v & 0x0Fu]);
}

static void sg_sputline(sg_sbuf_t* b, const char* s) {
    sg_sputs(b, s);
    sg_sputc(b, '\n');
}

static size_t sg_serialize_sig(const triada_subghz_signal_t* sig, char* out, size_t cap) {
    sg_sbuf_t b;
    b.out = out;
    b.cap = cap;
    b.pos = 0;
    b.truncated = false;

    const char* preset = triada_subghz_preset_name((triada_subghz_preset_t)sig->preset);

    if (sig->raw) {
        sg_sputline(&b, "Filetype: Flipper SubGhz RAW File");
        sg_sputline(&b, "Version: 1");
        sg_sputs(&b, "Frequency: ");
        sg_sputu(&b, (unsigned long)sig->frequency);
        sg_sputc(&b, '\n');
        sg_sputs(&b, "Preset: ");
        sg_sputline(&b, preset);
        sg_sputline(&b, "Protocol: RAW");
        /* RAW_Data: signed values (positive = high, negative = low), 16 per
         * line, each line carrying its own RAW_Data key (Flipper layout). */
        size_t per_line = 16u;
        for (size_t i = 0; i < sig->raw_count; i++) {
            if ((i % per_line) == 0u) {
                sg_sputs(&b, "RAW_Data: ");
            }
            uint8_t level = (uint8_t)((sig->raw_first_level + (uint8_t)(i & 1u)) & 1u);
            if (level == 0u) {
                sg_sputc(&b, '-');
            }
            sg_sputu(&b, (unsigned long)sig->raw_data[i]);
            if (((i + 1u) % per_line) == 0u || (i + 1u) == sig->raw_count) {
                sg_sputc(&b, '\n');
            } else {
                sg_sputc(&b, ' ');
            }
        }
    } else {
        sg_sputline(&b, "Filetype: Flipper SubGhz Key File");
        sg_sputline(&b, "Version: 1");
        sg_sputs(&b, "Frequency: ");
        sg_sputu(&b, (unsigned long)sig->frequency);
        sg_sputc(&b, '\n');
        sg_sputs(&b, "Preset: ");
        sg_sputline(&b, preset);
        const char* pname = (sig->protocol[0] != '\0') ? sig->protocol : "Princeton";
        sg_sputs(&b, "Protocol: ");
        sg_sputline(&b, pname);
        sg_sputs(&b, "Bit: ");
        sg_sputu(&b, (unsigned long)sig->bit);
        sg_sputc(&b, '\n');
        /* Key: 8 big-endian bytes of the 64-bit key (Flipper layout). */
        uint64_t key = (uint64_t)sig->key;
        sg_sputs(&b, "Key: ");
        for (int i = 0; i < 8; i++) {
            sg_sputhex2(&b, (uint8_t)((key >> (8 * (7 - i))) & 0xFFu));
            if (i != 7) {
                sg_sputc(&b, ' ');
            }
        }
        sg_sputc(&b, '\n');
        /* Flipper writes TE only for protocols that need it (Princeton). */
        if (strcmp(pname, "Princeton") == 0) {
            sg_sputs(&b, "TE: ");
            sg_sputu(&b, (unsigned long)sig->te);
            sg_sputc(&b, '\n');
        }
    }

    if (b.truncated) {
        return 0;
    }
    if (out != NULL && cap != 0u) {
        b.out[b.pos] = '\0';
    }
    return b.pos;
}

size_t triada_subghz_sub_serialize(const triada_subghz_signal_t* sig, char* out, size_t cap) {
    if (sig == NULL) {
        return 0;
    }
    if (out != NULL && cap != 0u) {
        out[0] = '\0';
    }
    if (sig->frequency == 0u) {
        return 0;
    }
    if (sig->raw) {
        if (sig->raw_data == NULL || sig->raw_count == 0u) {
            return 0;
        }
    } else {
        sg_proto_id_t pid =
            (sig->protocol[0] != '\0') ? sg_proto_by_name(sig->protocol) : SG_PROTO_PRINCETON;
        if (pid == SG_PROTO_UNKNOWN || !sg_proto_bits_ok(pid, sig->bit)) {
            return 0; /* only supported static key files can be written */
        }
    }
    /* Size pass: out == NULL only counts bytes. */
    if (out == NULL || cap == 0u) {
        return sg_serialize_sig(sig, NULL, 0u);
    }
    return sg_serialize_sig(sig, out, cap);
}

/* ------------------------------------------------------------------ */
/* OOK signal analyzer (PT2262/EV1527-style PWM detection)              */
/* ------------------------------------------------------------------ */

/* Durations are accepted within +-40% of their nominal width; the band
 * helper tests nominal*lo10/10 .. nominal*hi10/10 us (no overflow: d and
 * te are <= 65535 and the multipliers are <= 420). */
#define SG_ANZ_MIN_BITS 8u   /* shortest frame counted as a plausible decode */
#define SG_ANZ_MAX_BITS 32u  /* maximum bits decoded per frame */
#define SG_ANZ_CAND_CAP 192u /* TE candidate samples kept per cluster */

static bool sg_anz_band(uint16_t d, uint32_t te, uint32_t lo10, uint32_t hi10) {
    uint32_t x = (uint32_t)d * 10u;
    return x >= te * lo10 && x <= te * hi10;
}

/* Level of duration element i (0 = low / carrier off). */
static uint8_t sg_anz_level(uint8_t first_level, size_t i) {
    return (uint8_t)((first_level ^ (i & 1u)) & 1u);
}

/* Canonical pilot: HIGH ~1*TE followed by LOW ~30*TE (ratio band 18..42). */
static bool sg_anz_pilot_a(const uint16_t* d, size_t count, uint8_t fl, size_t i, uint32_t te) {
    return i + 1u < count && sg_anz_level(fl, i) == 1u &&
           sg_anz_band(d[i], te, 6u, 14u) && sg_anz_level(fl, i + 1u) == 0u &&
           sg_anz_band(d[i + 1u], te, 180u, 420u);
}

/* Inverted pilot (marks/spaces swapped): HIGH ~30*TE. The preceding LOW
 * ~TE pulse may be merged into the leading idle gap, so it is not checked;
 * the 18..42 band cannot match plain TE/3*TE bit pulses. */
static bool sg_anz_pilot_b(const uint16_t* d, size_t count, uint8_t fl, size_t i, uint32_t te) {
    return i < count && sg_anz_level(fl, i) == 1u && sg_anz_band(d[i], te, 180u, 420u);
}

/* Could (d[p], d[p+1]) be a canonical bit pair (HIGH TE/3*TE + LOW TE/3*TE,
 * both halves strictly pulse-width sized, no merged gap)? */
static bool sg_anz_bitpair_a(const uint16_t* d, size_t count, uint8_t fl, size_t p, uint32_t te) {
    return p + 1u < count && sg_anz_level(fl, p) == 1u &&
           (sg_anz_band(d[p], te, 6u, 14u) || sg_anz_band(d[p], te, 18u, 42u)) &&
           sg_anz_level(fl, p + 1u) == 0u &&
           (sg_anz_band(d[p + 1u], te, 6u, 14u) || sg_anz_band(d[p + 1u], te, 18u, 42u));
}

typedef struct {
    uint32_t key;
    uint8_t bits;
    uint8_t ratio;
    size_t next;
    bool complete;
} sg_anz_frame_t;

/* Decode the PWM frame anchored at the pilot index `pilot` (canonical: the
 * pair (pilot, pilot+1), bits start at pilot+2; inverted: the single HIGH
 * at `pilot`, bits start at pilot+1). Bits are packed MSB-first; decoding
 * stops at the next frame's pilot, on junk widths, at the end of data or
 * after 32 bits. Known wart: a stream that ends exactly with a pilot pair
 * gains one phantom bit (indistinguishable from a final bit whose LOW
 * merged with the capture gap). */
static void sg_anz_decode(const uint16_t* d, size_t count, uint8_t fl, size_t pilot,
                          uint32_t te, bool swap, sg_anz_frame_t* fr) {
    size_t p = pilot + (swap ? 1u : 2u);
    uint32_t key = 0;
    uint8_t nbits = 0;
    if (swap) {
        fr->ratio = 0u;
        if (pilot >= 1u && sg_anz_level(fl, pilot - 1u) == 0u) {
            uint32_t r = ((uint32_t)d[pilot - 1u] + te / 2u) / te;
            fr->ratio = (r > 255u) ? 255u : (uint8_t)r;
        }
    } else {
        uint32_t r = ((uint32_t)d[pilot + 1u] + te / 2u) / te;
        fr->ratio = (r > 255u) ? 255u : (uint8_t)r;
    }
    for (;;) {
        uint8_t bit;
        if (!swap) {
            if (sg_anz_pilot_a(d, count, fl, p, te)) {
                /* A pilot-shaped pair whose LOW is gap-sized can also be the
                 * final bit pair with its LOW merged into the frame gap
                 * (25..27*TE vs the pilot's 30*TE). Look ahead: a pilot-
                 * shaped successor means this pair was the final bit and the
                 * frame ends here (count it); a bit-shaped successor means
                 * this really is the next frame's pilot (stop without
                 * counting); junk/EOF means it was the final bit as well. */
                bool ambiguous = sg_anz_band(d[p], te, 6u, 14u) &&
                                 sg_anz_band(d[p + 1u], te, 180u, 420u);
                if (!ambiguous) {
                    break;
                }
                bool next_pilot = sg_anz_pilot_a(d, count, fl, p + 2u, te);
                bool next_bit = sg_anz_bitpair_a(d, count, fl, p + 2u, te);
                if (!next_pilot && next_bit) {
                    break;
                }
                /* merged final bit: HIGH is TE-width -> bit 0 */
                key = (key << 1) | 0u;
                nbits++;
                p += 2u;
                break;
            }
            if (p + 1u >= count || sg_anz_level(fl, p) != 1u) {
                break;
            }
            if (sg_anz_band(d[p], te, 6u, 14u)) {
                bit = 0u;
            } else if (sg_anz_band(d[p], te, 18u, 42u)) {
                bit = 1u;
            } else {
                break;
            }
            /* LOW half: TE (bit 1), 3*TE (bit 0) or the inter-frame gap
             * merged into the last bit's low (25..27*TE) - all consumed. */
            if (sg_anz_level(fl, p + 1u) != 0u || !sg_anz_band(d[p + 1u], te, 6u, 400u)) {
                break;
            }
        } else {
            if (sg_anz_pilot_b(d, count, fl, p, te)) {
                break;
            }
            if (p + 1u < count && sg_anz_pilot_b(d, count, fl, p + 1u, te)) {
                /* the pair's HIGH is gap-sized: either the next frame's
                 * pilot or the final bit with its HIGH merged into the gap */
                bool boundary_bit = sg_anz_level(fl, p) == 0u && sg_anz_level(fl, p + 1u) == 1u &&
                                    (sg_anz_band(d[p], te, 6u, 14u) ||
                                     sg_anz_band(d[p], te, 18u, 42u)) &&
                                    sg_anz_band(d[p + 1u], te, 180u, 420u);
                if (!boundary_bit) {
                    break;
                }
            }
            if (p + 1u >= count || sg_anz_level(fl, p) != 0u) {
                break;
            }
            if (sg_anz_band(d[p], te, 6u, 14u)) {
                bit = 0u;
            } else if (sg_anz_band(d[p], te, 18u, 42u)) {
                bit = 1u;
            } else {
                break;
            }
            if (sg_anz_level(fl, p + 1u) != 1u) {
                break;
            }
            if (sg_anz_band(d[p + 1u], te, 6u, 42u)) {
                /* normal pulse-width HIGH half */
            } else if (sg_anz_band(d[p + 1u], te, 180u, 420u)) {
                /* merged final bit: count it, the frame ends here */
                key = (key << 1) | bit;
                nbits++;
                p += 2u;
                break;
            } else {
                break;
            }
        }
        key = (key << 1) | bit;
        nbits++;
        p += 2u;
        if (nbits >= SG_ANZ_MAX_BITS) {
            break;
        }
    }
    fr->key = key;
    fr->bits = nbits;
    fr->next = p;
    fr->complete = (nbits >= SG_ANZ_MIN_BITS);
}

/* One decode pass over the whole capture: scan for pilots, decode frames,
 * count repeats of the first decoded frame. Fills out on success. */
static bool sg_anz_pass(const uint16_t* d, size_t count, uint8_t fl, uint32_t te, bool swap,
                        triada_subghz_analysis_t* out) {
    size_t i = 0;
    bool have = false;
    uint32_t key0 = 0;
    uint8_t bits0 = 0;
    uint8_t ratio0 = 0;
    uint8_t repeats = 0;
    while (i < count) {
        bool pilot = swap ? sg_anz_pilot_b(d, count, fl, i, te)
                          : sg_anz_pilot_a(d, count, fl, i, te);
        if (!pilot) {
            i++;
            continue;
        }
        sg_anz_frame_t fr;
        sg_anz_decode(d, count, fl, i, te, swap, &fr);
        if (fr.complete) {
            if (!have) {
                have = true;
                key0 = fr.key;
                bits0 = fr.bits;
                ratio0 = fr.ratio;
                repeats = 1u;
            } else if (fr.key == key0 && fr.bits == bits0 && repeats < 255u) {
                repeats++;
            }
            i = fr.next;
        } else {
            i += 2u; /* rescan just past this (probably false) pilot */
        }
    }
    if (!have || bits0 < SG_ANZ_MIN_BITS) {
        return false;
    }
    out->valid = true;
    out->key = key0;
    out->bit_count = bits0;
    out->te_us = (te > 65535u) ? 65535u : (uint16_t)te;
    out->repeats = repeats;
    out->sync_ratio = ratio0;
    out->inverted = swap;
    if (bits0 == 24u && ratio0 >= 24u && ratio0 <= 36u) {
        strcpy(out->protocol, "Princeton");
    } else {
        strcpy(out->protocol, "PWM");
    }
    return true;
}

/* Median of a small sample (insertion sort; n <= SG_ANZ_CAND_CAP). */
static uint16_t sg_anz_median(uint16_t* a, size_t n) {
    for (size_t i = 1; i < n; i++) {
        uint16_t v = a[i];
        size_t j = i;
        while (j > 0u && a[j - 1u] > v) {
            a[j] = a[j - 1u];
            j--;
        }
        a[j] = v;
    }
    return a[n / 2u];
}

void triada_subghz_analysis_init(triada_subghz_analysis_t* out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    strcpy(out->protocol, "Unknown");
}

bool triada_subghz_analyze(const uint16_t* durations_us, size_t count, uint8_t first_level,
                           triada_subghz_analysis_t* out) {
    if (out == NULL) {
        return false;
    }
    triada_subghz_analysis_init(out);
    if (durations_us == NULL || count == 0u) {
        return false;
    }
    out->pulses = (count > 65535u) ? 65535u : (uint16_t)count;

    /* TE candidates from HIGH-level widths: the smallest widths cluster
     * around TE, the next cluster around 3*TE (its median / 3 is a second
     * candidate), min/3 covers keys whose HIGH side has no TE-width pulse
     * (e.g. inverted all-zero keys where the smallest HIGH is 3*TE). */
    uint16_t buf1[SG_ANZ_CAND_CAP];
    uint16_t buf2[SG_ANZ_CAND_CAP];
    size_t n1 = 0;
    size_t n2 = 0;
    uint32_t min_high = 0;
    for (size_t i = 0; i < count; i++) {
        uint16_t v = durations_us[i];
        if (v == 0u || sg_anz_level(first_level, i) != 1u) {
            continue;
        }
        if (min_high == 0u || (uint32_t)v < min_high) {
            min_high = v;
        }
    }
    if (min_high == 0u) {
        return false; /* nothing ever transmits */
    }
    uint32_t thr1 = min_high * 2u;
    uint32_t thr2 = min_high * 6u;
    for (size_t i = 0; i < count; i++) {
        uint16_t v = durations_us[i];
        if (v == 0u || sg_anz_level(first_level, i) != 1u) {
            continue;
        }
        uint32_t v32 = v;
        if (v32 <= thr1) {
            if (n1 < SG_ANZ_CAND_CAP) {
                buf1[n1++] = v;
            }
        } else if (v32 <= thr2) {
            if (n2 < SG_ANZ_CAND_CAP) {
                buf2[n2++] = v;
            }
        }
    }
    uint32_t cands[4];
    size_t ncand = 0;
    if (n1 > 0u) {
        cands[ncand++] = sg_anz_median(buf1, n1);
    }
    if (n2 > 0u) {
        cands[ncand++] = ((uint32_t)sg_anz_median(buf2, n2) + 1u) / 3u;
    }
    cands[ncand++] = min_high;
    if (min_high >= 3u) {
        cands[ncand++] = min_high / 3u;
    }
    /* Dedupe candidates within +-10% and try the plain polarity first, then
     * the inverted one (plain Princeton/PWM signals always decode plain). */
    uint32_t uniq[4];
    size_t nu = 0;
    for (size_t i = 0; i < ncand; i++) {
        uint32_t v = cands[i];
        if (v == 0u) {
            continue;
        }
        bool dup = false;
        for (size_t j = 0; j < nu; j++) {
            uint32_t x = v * 10u;
            if (x >= uniq[j] * 9u && x <= uniq[j] * 11u) {
                dup = true;
                break;
            }
        }
        if (!dup && nu < 4u) {
            uniq[nu++] = v;
        }
    }
    /* Static protocol pack first (CAME / Nice FLO / GateTX / Linear): their
     * 2T/3T frames with LOW-first bit pairs could otherwise be half-matched
     * by the generic PWM pass below. */
    if (sg_proto_analyze(durations_us, count, first_level, out)) {
        return true;
    }
    for (size_t k = 0; k < nu; k++) {
        if (sg_anz_pass(durations_us, count, first_level, uniq[k], false, out)) {
            return true;
        }
    }
    for (size_t k = 0; k < nu; k++) {
        if (sg_anz_pass(durations_us, count, first_level, uniq[k], true, out)) {
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* PWM frame builder + key brute force                                  */
/* ------------------------------------------------------------------ */

size_t triada_subghz_pwm_build(uint32_t key, uint8_t bits, uint16_t te, uint16_t* out,
                               size_t cap) {
    if (out == NULL || bits == 0u || bits > 32u || te == 0u) {
        return 0;
    }
    if ((uint32_t)te * 30u > 65535u) {
        return 0; /* every duration must fit uint16_t */
    }
    size_t need = 3u + 2u * (size_t)bits;
    if (cap < need) {
        return 0;
    }
    uint32_t k = (bits >= 32u) ? key : (key & ((1u << bits) - 1u));
    size_t n = 0;
    out[n++] = (uint16_t)((uint32_t)te * 24u); /* low gap */
    out[n++] = te;                             /* pilot HIGH */
    out[n++] = (uint16_t)((uint32_t)te * 30u); /* pilot LOW */
    for (int i = (int)bits - 1; i >= 0; i--) {
        if (((k >> (uint32_t)i) & 1u) != 0u) {
            out[n++] = (uint16_t)((uint32_t)te * 3u);
            out[n++] = te;
        } else {
            out[n++] = te;
            out[n++] = (uint16_t)((uint32_t)te * 3u);
        }
    }
    return n;
}

/* Single global engine instance: the UI drives it step-by-step, so there
 * is never more than one brute-force session in flight. */
static struct {
    bool running;
    uint32_t freq_hz;
    uint16_t te_us;
    uint8_t bits;
    uint8_t repeats;
    uint32_t cur;     /* next key to transmit */
    uint32_t end;     /* last key (inclusive) */
    uint32_t tried;   /* frames actually transmitted */
    uint32_t total;   /* keys in the masked range */
    uint32_t current; /* last key transmitted */
} sg_brute;

bool triada_subghz_brute_start(triada_subghz_t* dev, const triada_subghz_brute_cfg_t* cfg) {
    if (!sg_valid(dev) || cfg == NULL) {
        return false;
    }
    if (cfg->bits == 0u || cfg->bits > 32u || cfg->te_us == 0u) {
        return false;
    }
    if ((uint32_t)cfg->te_us * 30u > 65535u) {
        return false;
    }
    uint32_t mask = (cfg->bits >= 32u) ? 0xFFFFFFFFu : ((1u << cfg->bits) - 1u);
    uint32_t start = cfg->start_key & mask;
    uint32_t end = cfg->end_key & mask;
    if (start > end) {
        return false;
    }
    if (!triada_subghz_set_frequency(dev, cfg->freq_hz)) {
        return false;
    }
    uint8_t repeats = cfg->repeats;
    if (repeats < 1u) {
        repeats = 1u;
    }
    if (repeats > 10u) {
        repeats = 10u;
    }
    uint64_t total = (uint64_t)end - (uint64_t)start + 1u;
    sg_brute.running = true;
    sg_brute.freq_hz = cfg->freq_hz;
    sg_brute.te_us = cfg->te_us;
    sg_brute.bits = cfg->bits;
    sg_brute.repeats = repeats;
    sg_brute.cur = start;
    sg_brute.end = end;
    sg_brute.tried = 0;
    sg_brute.total = (total > (uint64_t)0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)total;
    sg_brute.current = start;
    return true;
}

bool triada_subghz_brute_step(triada_subghz_t* dev) {
    if (dev == NULL || !sg_brute.running) {
        return false;
    }
    uint16_t frame[3u + 2u * 32u];
    size_t n = triada_subghz_pwm_build(sg_brute.cur, sg_brute.bits, sg_brute.te_us, frame,
                                       sizeof(frame) / sizeof(frame[0]));
    if (n == 0u) { /* unreachable after start validation; stop safely */
        sg_brute.running = false;
        return false;
    }
    bool sent = triada_subghz_replay(dev, frame, n, sg_brute.freq_hz, sg_brute.repeats);
    if (sent) {
        sg_brute.tried++;
        sg_brute.current = sg_brute.cur;
    }
    bool last = (sg_brute.cur == sg_brute.end);
    if (last) {
        sg_brute.running = false;
    } else {
        sg_brute.cur++;
    }
    return !last;
}

void triada_subghz_brute_stop(triada_subghz_t* dev) {
    (void)dev;
    sg_brute.running = false;
}

bool triada_subghz_brute_running(const triada_subghz_t* dev) {
    (void)dev;
    return sg_brute.running;
}

uint32_t triada_subghz_brute_tried(const triada_subghz_t* dev) {
    (void)dev;
    return sg_brute.tried;
}

uint32_t triada_subghz_brute_total(const triada_subghz_t* dev) {
    (void)dev;
    return sg_brute.total;
}

uint32_t triada_subghz_brute_current(const triada_subghz_t* dev) {
    (void)dev;
    return sg_brute.current;
}
