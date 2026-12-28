/*
 * test_ble_core.c - host tests (MSVC) for the triada_ble pure core.
 *
 * Compiles together with components/triada_ble/src/triada_ble_core.c.
 * Covers: AD structure validity of every spam mode payload, ALL-mode
 * mode cycling, RANDOM payload variation, rotation variants, address
 * generation, capacity/argument error handling, name parsing and
 * address formatting.
 */

#include "../../components/triada_ble/include/triada_ble.h"

#include <stdio.h>
#include <string.h>

static int g_checks;
static int g_failed;

#define REQUIRE(cond)                                                     \
    do {                                                                  \
        g_checks++;                                                       \
        if (!(cond)) {                                                    \
            g_failed++;                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                 \
    } while (0)

/* Recognized AD structure type bytes. */
static const uint8_t VALID_TYPES[] = {
    0x01, 0x02, 0x03, 0x05, 0x08, 0x09, 0x0A, 0x12, 0x16, 0x19, 0xFF
};

/*
 * Walk AD structures of an advertising bundle.
 * Sets *truncated when the final structure claims more bytes than are
 * present (allowed only for the Samsung Buds payload, see README).
 * Sets *bad_type when a complete structure carries an unknown type byte.
 * Returns the number of complete structures, or -1 on hard failure.
 */
static int validate_adv(const uint8_t* d, size_t len, int* truncated, int* bad_type)
{
    int complete = 0;
    size_t pos = 0;

    *truncated = 0;
    *bad_type = 0;
    if (len == 0 || len > 31) {
        return -1;
    }
    while (pos < len) {
        uint8_t ad_len = d[pos];
        if (ad_len == 0) {
            *truncated = 1; /* zero-length structure terminates the data */
            break;
        }
        if (pos + 1u + (size_t)ad_len > len) {
            *truncated = 1;
            break;
        }
        {
            uint8_t type = d[pos + 1u];
            int ok = 0;
            size_t i;
            for (i = 0; i < sizeof(VALID_TYPES); i++) {
                if (VALID_TYPES[i] == type) {
                    ok = 1;
                    break;
                }
            }
            if (!ok) {
                *bad_type = 1;
            }
            if (ad_len < 2) {
                *bad_type = 1; /* complete structure must carry data */
            }
        }
        pos += 1u + (size_t)ad_len;
        complete++;
    }
    if (!*truncated && pos != len) {
        return -1;
    }
    return complete;
}

/* Identify which spam mode a payload belongs to, by its marker bytes. */
static int classify(const uint8_t* d, size_t len)
{
    if (len >= 11 && d[1] == 0xFF && d[2] == 0x4C) {
        return TRIADA_BLE_SPAM_APPLE; /* Continuity, Apple 0x004C */
    }
    if (len >= 4 && d[1] == 0x03 && d[2] == 0x2C && d[3] == 0xFE) {
        return TRIADA_BLE_SPAM_GOOGLE; /* Fast Pair service 0xFE2C */
    }
    if (len >= 3 && d[1] == 0xFF && d[2] == 0x75) {
        return TRIADA_BLE_SPAM_SAMSUNG; /* Easy Setup, Samsung 0x0075 */
    }
    if (len >= 7 && d[1] == 0xFF && d[2] == 0x06) {
        return TRIADA_BLE_SPAM_MICROSOFT; /* Swift Pair, Microsoft 0x0006 */
    }
    if (len >= 6 && d[0] == 0x02 && d[1] == 0x01 && d[2] == 0x06 && d[4] == 0x09) {
        return TRIADA_BLE_SPAM_RANDOM; /* flags + local name */
    }
    return -1;
}

/* Every mode builds a structurally valid payload <= 31 bytes. */
static void test_mode_payloads(void)
{
    uint8_t buf[64];
    uint8_t addr[6];
    int m;

    triada_ble_core_seed(0xBEEF);
    for (m = 0; m < TRIADA_BLE_SPAM_MODE_COUNT; m++) {
        size_t len = triada_ble_core_build_adv((triada_ble_spam_mode_t)m, buf, 31, addr);
        int truncated, bad_type, complete;

        REQUIRE(len > 0);
        REQUIRE(len <= 31);
        complete = validate_adv(buf, len, &truncated, &bad_type);
        REQUIRE(complete > 0);
        REQUIRE(bad_type == 0);
        if (m == TRIADA_BLE_SPAM_SAMSUNG) {
            REQUIRE(truncated == 1); /* documented Buds trailer quirk */
        } else {
            REQUIRE(truncated == 0);
        }
        REQUIRE((addr[5] & 0xC0) == 0xC0); /* static random address */
        if (m == TRIADA_BLE_SPAM_ALL) {
            /* ALL builds the payload of the next mode in its cycle. */
            REQUIRE(classify(buf, len) >= 0);
        } else {
            REQUIRE(classify(buf, len) == m);
        }
        REQUIRE(triada_ble_core_last_label() != NULL);
        REQUIRE(triada_ble_core_last_label()[0] != '\0');
    }
}

/* ALL cycles APPLE -> GOOGLE -> SAMSUNG -> MICROSOFT -> RANDOM. */
static void test_all_cycle(void)
{
    const triada_ble_spam_mode_t expect[5] = {
        TRIADA_BLE_SPAM_APPLE,
        TRIADA_BLE_SPAM_GOOGLE,
        TRIADA_BLE_SPAM_SAMSUNG,
        TRIADA_BLE_SPAM_MICROSOFT,
        TRIADA_BLE_SPAM_RANDOM,
    };
    uint8_t buf[31];
    uint8_t addr[6];
    int i;

    /* seed() resets the rotation state: the cycle starts at APPLE. */
    triada_ble_core_seed(42);
    for (i = 0; i < 10; i++) {
        size_t len = triada_ble_core_build_adv(TRIADA_BLE_SPAM_ALL, buf, 31, addr);
        REQUIRE(len > 0);
        REQUIRE(len <= 31);
        REQUIRE(classify(buf, len) == expect[i % 5]);
    }
}

/* RANDOM mode varies payload bytes between builds and seeds. */
static void test_random_varies(void)
{
    uint8_t a[31];
    uint8_t b[31];
    uint8_t c[31];
    uint8_t addr[6];
    size_t la, lb, lc;

    triada_ble_core_seed(1234);
    la = triada_ble_core_build_adv(TRIADA_BLE_SPAM_RANDOM, a, 31, addr);
    lb = triada_ble_core_build_adv(TRIADA_BLE_SPAM_RANDOM, b, 31, addr);
    REQUIRE(la > 0);
    REQUIRE(lb > 0);
    REQUIRE(la != lb || memcmp(a, b, la) != 0);

    triada_ble_core_seed(1);
    la = triada_ble_core_build_adv(TRIADA_BLE_SPAM_RANDOM, a, 31, addr);
    triada_ble_core_seed(2);
    lc = triada_ble_core_build_adv(TRIADA_BLE_SPAM_RANDOM, c, 31, addr);
    REQUIRE(la != lc || memcmp(a, c, (la < lc ? la : lc)) != 0);

    /* RANDOM payload itself must be a valid AD bundle. */
    {
        int truncated, bad_type;
        triada_ble_core_seed(777);
        la = triada_ble_core_build_adv(TRIADA_BLE_SPAM_RANDOM, a, 31, addr);
        REQUIRE(validate_adv(a, la, &truncated, &bad_type) > 0);
        REQUIRE(truncated == 0);
        REQUIRE(bad_type == 0);
    }
}

/* Per-mode variants rotate: Apple mixes popups and action modals,
 * Samsung alternates Buds/Watch, Microsoft rotates names. */
static void test_rotation_variants(void)
{
    uint8_t buf[31];
    uint8_t addr[6];
    int action_modals = 0;
    int popups = 0;
    int i;

    triada_ble_core_seed(99);

    for (i = 0; i < 6; i++) {
        size_t len = triada_ble_core_build_adv(TRIADA_BLE_SPAM_APPLE, buf, 31, addr);
        REQUIRE(classify(buf, len) == TRIADA_BLE_SPAM_APPLE);
        if (len == 11) {
            action_modals++;
        } else if (len == 31) {
            popups++;
        }
    }
    REQUIRE(action_modals == 1); /* every 5th build */
    REQUIRE(popups == 5);

    for (i = 0; i < 4; i++) {
        size_t len = triada_ble_core_build_adv(TRIADA_BLE_SPAM_SAMSUNG, buf, 31, addr);
        REQUIRE(classify(buf, len) == TRIADA_BLE_SPAM_SAMSUNG);
        REQUIRE(len == 31 || len == 15); /* buds or watch */
    }

    {
        uint8_t m1[31];
        uint8_t m2[31];
        uint8_t m3[31];
        size_t l1 = triada_ble_core_build_adv(TRIADA_BLE_SPAM_MICROSOFT, m1, 31, addr);
        size_t l2 = triada_ble_core_build_adv(TRIADA_BLE_SPAM_MICROSOFT, m2, 31, addr);
        size_t l3 = triada_ble_core_build_adv(TRIADA_BLE_SPAM_MICROSOFT, m3, 31, addr);
        /* Names rotate, so consecutive payloads differ; table names have
         * different lengths, so lengths may differ as well. */
        REQUIRE(l1 > 7 && l2 > 7 && l3 > 7);
        REQUIRE(memcmp(m1, m2, (l1 < l2 ? l1 : l2)) != 0);
        REQUIRE(memcmp(m2, m3, (l2 < l3 ? l2 : l3)) != 0);
        REQUIRE(memcmp(m1, m3, (l1 < l3 ? l1 : l3)) != 0);
    }
}

/* Invalid arguments and too-small capacities fail cleanly. */
static void test_error_paths(void)
{
    uint8_t small[4];
    uint8_t buf[31];
    uint8_t addr[6];
    uint8_t a1[6];
    uint8_t a2[6];
    int m;
    int i;
    int distinct = 0;

    for (m = 0; m <= TRIADA_BLE_SPAM_MODE_COUNT; m++) {
        REQUIRE(triada_ble_core_build_adv((triada_ble_spam_mode_t)m, small,
                                          sizeof(small), addr) == 0);
    }
    REQUIRE(triada_ble_core_build_adv(TRIADA_BLE_SPAM_APPLE, NULL, 31, addr) == 0);
    REQUIRE(triada_ble_core_build_adv(TRIADA_BLE_SPAM_APPLE, buf, 0, addr) == 0);

    /* Addresses vary across builds. */
    {
        memset(a2, 0, sizeof(a2));
        triada_ble_core_seed(2024);
        for (i = 0; i < 8; i++) {
            (void)triada_ble_core_build_adv(TRIADA_BLE_SPAM_RANDOM, buf, 31, a1);
            if (memcmp(a1, a2, 6) != 0) {
                distinct++;
            }
            memcpy(a2, a1, 6);
        }
        REQUIRE(distinct == 8); /* 6 random bytes, collision chance tiny */
    }
}

/* Name parsing: complete name preferred over shortened, truncated
 * tails tolerated, output clamped to the buffer. */
static void test_parse_name(void)
{
    char name[32];
    size_t n;

    /* Complete name wins over the earlier shortened one. */
    {
        /* flags(3) + short name "AB"(4) + complete name "ABCDE"(7) */
        const uint8_t adv[] = {
            0x02, 0x01, 0x06,
            0x03, 0x08, 'A', 'B',
            0x06, 0x09, 'A', 'B', 'C', 'D', 'E',
        };
        n = triada_ble_core_parse_name(adv, sizeof(adv), name, sizeof(name));
        REQUIRE(n == 5);
        REQUIRE(strcmp(name, "ABCDE") == 0);
    }

    /* Shortened name used when no complete name exists. */
    {
        const uint8_t adv[] = { 0x03, 0x08, 'X', 'Y' };
        n = triada_ble_core_parse_name(adv, sizeof(adv), name, sizeof(name));
        REQUIRE(n == 2);
        REQUIRE(strcmp(name, "XY") == 0);
    }

    /* Truncated final structure is tolerated, earlier name kept. */
    {
        /* complete name "OK"(4), then a length byte claiming 16 bytes
         * with only 1 byte present */
        const uint8_t adv[] = { 0x03, 0x09, 'O', 'K', 0x10, 0xFF };
        n = triada_ble_core_parse_name(adv, sizeof(adv), name, sizeof(name));
        REQUIRE(n == 2);
        REQUIRE(strcmp(name, "OK") == 0);
    }

    /* No name in the data. */
    {
        const uint8_t adv[] = { 0x02, 0x01, 0x06 };
        n = triada_ble_core_parse_name(adv, sizeof(adv), name, sizeof(name));
        REQUIRE(n == 0);
        REQUIRE(name[0] == '\0');
    }

    /* Output clamped to cap - 1. */
    {
        const uint8_t adv[] = { 0x0A, 0x09, '1', '2', '3', '4', '5', '6', '7', '8', '9' };
        char tiny[4];
        n = triada_ble_core_parse_name(adv, sizeof(adv), tiny, sizeof(tiny));
        REQUIRE(n == 3);
        REQUIRE(strcmp(tiny, "123") == 0);
    }

    /* NULL / empty inputs. */
    REQUIRE(triada_ble_core_parse_name(NULL, 10, name, sizeof(name)) == 0);
    REQUIRE(triada_ble_core_parse_name((const uint8_t*)"", 0, name, sizeof(name)) == 0);
    n = triada_ble_core_parse_name((const uint8_t*)"x", 1, NULL, 0);
    REQUIRE(n == 0);
}

/* Address formatting (NimBLE little-endian order -> MSB-first string). */
static void test_format_addr(void)
{
    char out[32];
    const uint8_t addr[6] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0xC6 };

    REQUIRE(triada_ble_core_format_addr(addr, out, sizeof(out)));
    REQUIRE(strcmp(out, "C6:05:04:03:02:01") == 0);
    REQUIRE(!triada_ble_core_format_addr(addr, out, 17));
    REQUIRE(!triada_ble_core_format_addr(NULL, out, sizeof(out)));
    REQUIRE(!triada_ble_core_format_addr(addr, NULL, sizeof(out)));
}

/* Mode naming helper. */
static void test_mode_names(void)
{
    REQUIRE(strcmp(triada_ble_spam_mode_name(TRIADA_BLE_SPAM_APPLE), "Apple") == 0);
    REQUIRE(strcmp(triada_ble_spam_mode_name(TRIADA_BLE_SPAM_GOOGLE), "Google") == 0);
    REQUIRE(strcmp(triada_ble_spam_mode_name(TRIADA_BLE_SPAM_SAMSUNG), "Samsung") == 0);
    REQUIRE(strcmp(triada_ble_spam_mode_name(TRIADA_BLE_SPAM_MICROSOFT), "Microsoft") == 0);
    REQUIRE(strcmp(triada_ble_spam_mode_name(TRIADA_BLE_SPAM_RANDOM), "Random") == 0);
    REQUIRE(strcmp(triada_ble_spam_mode_name(TRIADA_BLE_SPAM_ALL), "All") == 0);
    REQUIRE(strcmp(triada_ble_spam_mode_name((triada_ble_spam_mode_t)99), "?") == 0);
}

int main(void)
{
    printf("triada_ble core tests (build " __DATE__ " " __TIME__ ")\n");

    test_mode_payloads();
    test_all_cycle();
    test_random_varies();
    test_rotation_variants();
    test_error_paths();
    test_parse_name();
    test_format_addr();
    test_mode_names();

    printf("%d checks, %d failures\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
