/*
 * triada_ble - BLE backend for TriadaOS: device scan and advertising spam.
 *
 * ESP side (triada_ble_esp.c) is built on the NimBLE host bundled with
 * ESP-IDF 5.4. Pure payload/logic code (triada_ble_core.c) compiles on a
 * host PC as well and is covered by host tests (tests/triada_ble).
 *
 * See components/triada_ble/README.md for sdkconfig requirements and
 * payload documentation.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Constants                                                           */
/* ------------------------------------------------------------------ */

/** Maximum length of legacy BLE advertising data (one HCI AD bundle). */
#define TRIADA_BLE_ADV_MAX_LEN 31u

/** Capacity of triada_ble_dev_t::name (includes the NUL terminator). */
#define TRIADA_BLE_NAME_CAP 32u

/* Spam payload rotation interval (ms). */
#define TRIADA_BLE_SPAM_INTERVAL_DEFAULT_MS 200u
#define TRIADA_BLE_SPAM_INTERVAL_MIN_MS     10u
#define TRIADA_BLE_SPAM_INTERVAL_MAX_MS     60000u

/* Scan duration (ms). */
#define TRIADA_BLE_SCAN_DEFAULT_DURATION_MS 2000u
#define TRIADA_BLE_SCAN_MAX_DURATION_MS     3600000u

/* ------------------------------------------------------------------ */
/* Types (API contract, ARCH.md 5.5)                                   */
/* ------------------------------------------------------------------ */

/**
 * One BLE device seen during a scan.
 *
 * addr[6] is stored in NimBLE byte order (little-endian): addr[0] is the
 * least significant byte of the 48-bit address, addr[5] the most
 * significant one. Use triada_ble_core_format_addr() for the conventional
 * "AA:BB:CC:DD:EE:FF" display string (MSB first).
 *
 * addr_type follows the BLE/NimBLE address types:
 *   0 = public, 1 = random static, 2 = reserved, 3 = random private.
 *
 * rssi is the RSSI of the last sighting, in dBm.
 */
typedef struct {
    char name[32];
    uint8_t addr[6];
    int8_t rssi;
    uint8_t addr_type;
} triada_ble_dev_t;

/**
 * BLE spam modes.
 *
 * Each mode advertises non-connectable payloads that imitate popular
 * devices (pairing popups on phones). Payloads and the advertiser address
 * rotate on every interval_ms tick:
 *   APPLE     - Apple Continuity (AirPods/Beats/AirTag popups, action modals)
 *   GOOGLE    - Google Fast Pair (service data 0xFE2C)
 *   SAMSUNG   - Samsung Easy Setup (Galaxy Buds / Watch, company id 0x0075)
 *   MICROSOFT - Microsoft Swift Pair (company id 0x0006)
 *   RANDOM    - random device name + random 16-bit service UUID
 *   ALL       - cycles APPLE -> GOOGLE -> SAMSUNG -> MICROSOFT -> RANDOM
 */
typedef enum {
    TRIADA_BLE_SPAM_APPLE = 0,
    TRIADA_BLE_SPAM_GOOGLE,
    TRIADA_BLE_SPAM_SAMSUNG,
    TRIADA_BLE_SPAM_MICROSOFT,
    TRIADA_BLE_SPAM_RANDOM,
    TRIADA_BLE_SPAM_ALL,
    TRIADA_BLE_SPAM_MODE_COUNT
} triada_ble_spam_mode_t;

/* ------------------------------------------------------------------ */
/* ESP backend API                                                     */
/* ------------------------------------------------------------------ */

/**
 * Bring up the NimBLE host and wait for host-controller sync.
 *
 * Safe to call multiple times (idempotent once synced). Blocks up to 5 s
 * waiting for sync on the first call. Must be called before scan/spam.
 *
 * @return true when the host is synced and ready.
 */
bool triada_ble_init(void);

/**
 * Tear the NimBLE host down completely (nimble_port_stop + deinit).
 * Stops spam and cancels an active scan first. After deinit(),
 * triada_ble_init() may be called again to restart the stack.
 */
void triada_ble_deinit(void);

/** true when the NimBLE host is initialized and synced. */
bool triada_ble_is_ready(void);

/**
 * Scan for BLE devices (active scan: sends SCAN_REQ to collect scan
 * responses, 100 ms interval / 100 ms window).
 *
 * Fills out[] with devices deduplicated by (address, address type);
 * repeated sightings refresh the RSSI and may upgrade the name (e.g. when
 * the complete name arrives in a scan response). Names are truncated to
 * TRIADA_BLE_NAME_CAP - 1 characters; devices without a name have an empty
 * name string.
 *
 * Refuses to run while BLE spam is active (stop the spam first).
 *
 * @param out         caller-allocated device list, may not be NULL.
 * @param max         capacity of out[] in elements, must be >= 1.
 * @param duration_ms scan duration in ms; 0 selects the default (2000 ms).
 * @return number of devices found (0..max), or -1 on error.
 */
int triada_ble_scan(triada_ble_dev_t* out, size_t max, uint32_t duration_ms);

/**
 * Start BLE advertising spam.
 *
 * Stops an active scan first. If spam is already running it is restarted
 * with the new parameters. Advertises non-connectable undirected
 * (BLE_GAP_CONN_MODE_NON) payloads on all three advertising channels with
 * a fresh random static advertiser address for every rotation; payload and
 * address change every interval_ms (0 selects the 200 ms default, clamped
 * to [10, 60000] ms).
 *
 * @param mode        payload family, see triada_ble_spam_mode_t.
 * @param interval_ms payload/address rotation period in ms.
 * @return true when the spam task is running.
 */
bool triada_ble_spam_start(triada_ble_spam_mode_t mode, uint32_t interval_ms);

/** Stop BLE advertising spam (blocks until the spam task has exited). */
void triada_ble_spam_stop(void);

/** true while the spam task is running. */
bool triada_ble_is_spamming(void);

/** true while a scan is in progress. */
bool triada_ble_is_scanning(void);

/**
 * Human-readable spam mode name ("Apple", "Google", "Samsung",
 * "Microsoft", "Random", "All"); "?" for invalid modes.
 */
const char* triada_ble_spam_mode_name(triada_ble_spam_mode_t mode);

/* ------------------------------------------------------------------ */
/* Pure core helpers (no ESP/NimBLE dependencies, host-testable)       */
/* ------------------------------------------------------------------ */

/**
 * Seed the core PRNG (xorshift32) used for payload randomization and
 * random advertiser addresses and reset the payload rotation state, so a
 * fixed seed always reproduces the same payload sequence (used by the
 * host tests). Call once after boot (the ESP backend seeds it from
 * esp_random()); the default seed makes host tests deterministic.
 * Not thread-safe while the spam task is running.
 */
void triada_ble_core_seed(uint32_t seed);

/**
 * Build the next advertising payload for a spam mode.
 *
 * Advances the internal rotation state (device ids, model ids, names,
 * random bytes) so consecutive calls produce varying payloads. Also
 * generates a fresh random static advertiser address (top two bits of the
 * MSB = 0b11) suitable for ble_hs_id_set_rnd().
 *
 * @param mode     spam mode (TRIADA_BLE_SPAM_ALL cycles all single modes).
 * @param buf      output buffer for the AD data bundle.
 * @param cap      buffer capacity in bytes; every payload fits in
 *                 TRIADA_BLE_ADV_MAX_LEN bytes.
 * @param rnd_addr optional 6-byte output for the random static address in
 *                 NimBLE byte order (may be NULL).
 * @return payload length in bytes (<= TRIADA_BLE_ADV_MAX_LEN), 0 on error
 *         (invalid mode, NULL buffer or capacity too small).
 */
size_t triada_ble_core_build_adv(triada_ble_spam_mode_t mode,
                                 uint8_t* buf,
                                 size_t cap,
                                 uint8_t rnd_addr[6]);

/**
 * Label of the payload built by the most recent triada_ble_core_build_adv()
 * call (e.g. "AirPods Pro", "Google FastPair", "Galaxy Watch Ultra").
 * Useful for UI display while spamming. Never NULL.
 */
const char* triada_ble_core_last_label(void);

/**
 * Parse the local device name out of a raw advertising data bundle.
 * Prefers the complete local name (AD type 0x09) over the shortened one
 * (0x08); tolerates a truncated final AD structure (as produced by some
 * real devices and by the Samsung Buds spam payload).
 *
 * @param adv  raw advertising data bytes, may be NULL.
 * @param len  length of adv in bytes.
 * @param out  output buffer, always NUL-terminated on return.
 * @param cap  capacity of out in bytes (name truncated to cap - 1 chars).
 * @return length of the copied name in bytes (0 when no name was found).
 */
size_t triada_ble_core_parse_name(const uint8_t* adv, size_t len, char* out, size_t cap);

/**
 * Format a NimBLE-order address as "AA:BB:CC:DD:EE:FF" (MSB first).
 * @param addr 6 bytes in NimBLE order (addr[0] = LSB).
 * @param out  output buffer, needs at least 18 bytes.
 * @param cap  capacity of out in bytes.
 * @return true on success.
 */
bool triada_ble_core_format_addr(const uint8_t addr[6], char* out, size_t cap);

#ifdef __cplusplus
}
#endif
