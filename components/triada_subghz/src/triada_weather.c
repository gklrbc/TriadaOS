/* triada_weather.c - Weather Station Sub-GHz protocol decoders for TriadaOS.
 *
 * Faithful C11 port of the decode state machines from the Flipper Zero /
 * Momentum "Weather Station" application
 * (applications_user/weather_station/protocols (C sources) and their shared helper
 * blocks in lib/subghz/blocks + lib/toolbox/manchester_decoder). Only the
 * decoders are ported; Flipper serialization and encoders are omitted.
 *
 * Pure C11: no ESP-IDF, no Flipper includes, no dynamic allocation.
 *
 * Duration convention: element i of a capture has level first_level ^ (i & 1),
 * 0 = carrier off. */

#include "triada_weather.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Sentinels and helpers (from ws_generic.h / blocks/math.h)            */
/* ------------------------------------------------------------------ */

#define WS_NO_ID 0xFFFFFFFFu
#define WS_NO_BATT 0xFF
#define WS_NO_HUMIDITY 0xFF
#define WS_NO_CHANNEL 0xFF
#define WS_NO_BTN 0xFF
#define WS_NO_TEMPERATURE (-273.0f)

/* locale_fahrenheit_to_celsius from the Flipper locale service */
#define TW_F_TO_C(temp_f) (((temp_f) - 32.0f) / 1.8f)

#define DURATION_DIFF(x, y) (((x) < (y)) ? ((y) - (x)) : ((x) - (y)))

#define bit_read(value, bit) (((value) >> (bit)) & 0x01)

/* ------------------------------------------------------------------ */
/* Shared decoder block (lib/subghz/blocks/decoder.h)                   */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t parser_step;
    uint32_t te_last;
    uint64_t decode_data;
    uint8_t decode_count_bit;
} tw_block_decoder_t;

static void tw_add_bit(tw_block_decoder_t* d, uint8_t bit) {
    d->decode_data = (d->decode_data << 1) | bit;
    d->decode_count_bit++;
}

/* subghz_protocol_blocks_add_to_128_bit */
static void tw_add_to_128_bit(tw_block_decoder_t* d, uint8_t bit, uint64_t* head_64_bit) {
    d->decode_count_bit++;
    if(d->decode_count_bit > 64u) {
        (*head_64_bit) = ((*head_64_bit) << 1) | (uint8_t)(d->decode_data >> 63);
    }
    d->decode_data = (d->decode_data << 1) | bit;
}



/* ------------------------------------------------------------------ */
/* Checksum / digest blocks (lib/subghz/blocks/math.c)                  */
/* ------------------------------------------------------------------ */

static uint64_t tw_reverse_key(uint64_t key, uint8_t bit_count) {
    uint64_t reverse_key = 0;
    for(uint8_t i = 0; i < bit_count; i++) {
        reverse_key = (reverse_key << 1) | bit_read(key, i);
    }
    return reverse_key;
}

static uint8_t tw_parity8(uint8_t byte) {
    byte ^= (uint8_t)(byte >> 4);
    byte &= 0xf;
    return (uint8_t)((0x6996 >> byte) & 1);
}

static uint8_t tw_parity_bytes(const uint8_t message[], size_t size) {
    uint8_t result = 0;
    for(size_t i = 0; i < size; i++) {
        result ^= tw_parity8(message[i]);
    }
    return result;
}

static uint8_t tw_add_bytes(const uint8_t message[], size_t size) {
    uint32_t result = 0;
    for(size_t i = 0; i < size; ++i) {
        result += message[i];
    }
    return (uint8_t)result;
}

static uint8_t tw_crc4(const uint8_t message[], size_t size, uint8_t polynomial, uint8_t init) {
    uint8_t remainder = (uint8_t)(init << 4); /* LSBs are unused */
    uint8_t poly = (uint8_t)(polynomial << 4);
    uint8_t bit;

    while(size--) {
        remainder ^= *message++;
        for(bit = 0; bit < 8; bit++) {
            if(remainder & 0x80) {
                remainder = (uint8_t)((remainder << 1) ^ poly);
            } else {
                remainder = (uint8_t)(remainder << 1);
            }
        }
    }
    return (uint8_t)((remainder >> 4) & 0x0f); /* discard the LSBs */
}

static uint8_t tw_crc8(const uint8_t message[], size_t size, uint8_t polynomial, uint8_t init) {
    uint8_t remainder = init;

    for(size_t byte = 0; byte < size; ++byte) {
        remainder ^= message[byte];
        for(uint8_t bit = 0; bit < 8; ++bit) {
            if(remainder & 0x80) {
                remainder = (uint8_t)((remainder << 1) ^ polynomial);
            } else {
                remainder = (uint8_t)(remainder << 1);
            }
        }
    }
    return remainder;
}

static uint8_t tw_lfsr_digest8(const uint8_t message[], size_t size, uint8_t gen, uint8_t key) {
    uint8_t sum = 0;
    for(size_t byte = 0; byte < size; ++byte) {
        uint8_t data = message[byte];
        for(int i = 7; i >= 0; --i) {
            /* XOR key into sum if data bit is set */
            if((data >> i) & 1) sum ^= key;

            /* roll the key right and apply the gen */
            if(key & 1) {
                key = (uint8_t)((key >> 1) ^ gen);
            } else {
                key = (uint8_t)(key >> 1);
            }
        }
    }
    return sum;
}

static uint8_t
    tw_lfsr_digest8_reflect(const uint8_t message[], size_t size, uint8_t gen, uint8_t key) {
    uint8_t sum = 0;
    /* Process message from last byte to first byte (reflected) */
    for(int byte = (int)size - 1; byte >= 0; --byte) {
        uint8_t data = message[byte];
        /* Process individual bits of each byte (reflected) */
        for(uint8_t i = 0; i < 8; ++i) {
            if((data >> i) & 1) {
                sum ^= key;
            }
            if(key & 0x80) {
                key = (uint8_t)((key << 1) ^ gen);
            } else {
                key = (uint8_t)(key << 1);
            }
        }
    }
    return sum;
}

/* ------------------------------------------------------------------ */
/* Manchester decoder (lib/toolbox/manchester_decoder.c)                */
/* ------------------------------------------------------------------ */

typedef enum {
    TwManchesterEventShortLow = 0,
    TwManchesterEventShortHigh = 2,
    TwManchesterEventLongLow = 4,
    TwManchesterEventLongHigh = 6,
    TwManchesterEventReset = 8
} tw_manchester_event_t;

typedef enum {
    TwManchesterStateStart1 = 0,
    TwManchesterStateMid1 = 1,
    TwManchesterStateMid0 = 2,
    TwManchesterStateStart0 = 3
} tw_manchester_state_t;

static bool tw_manchester_advance(
    tw_manchester_state_t state,
    tw_manchester_event_t event,
    tw_manchester_state_t* next_state,
    bool* data) {
    bool result = false;
    tw_manchester_state_t new_state;
    static const uint8_t transitions[] = {0b00000001, 0b10010001, 0b10011011, 0b11111011};
    const tw_manchester_state_t manchester_reset_state = TwManchesterStateMid1;

    if(event == TwManchesterEventReset) {
        new_state = manchester_reset_state;
    } else {
        new_state = (tw_manchester_state_t)((transitions[state] >> event) & 0x3);
        if(new_state == state) {
            new_state = manchester_reset_state;
        } else {
            if(new_state == TwManchesterStateMid0) {
                if(data) *data = false;
                result = true;
            } else if(new_state == TwManchesterStateMid1) {
                if(data) *data = true;
                result = true;
            }
        }
    }

    *next_state = new_state;
    return result;
}

/* ------------------------------------------------------------------ */
/* Generic output block (WSBlockGeneric)                                */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t data;
    uint32_t id;
    uint8_t data_count_bit;
    uint8_t battery_low;
    uint8_t humidity;
    uint8_t channel;
    uint8_t btn;
    float temp;
} tw_generic_t;

/* One decoder instance. All per-protocol extras live in one struct so the
 * whole registry can be stack-allocated per triada_weather_decode() call. */
typedef struct {
    tw_block_decoder_t d;
    tw_generic_t g;
    uint16_t header_count;
    tw_manchester_state_t manchester_state;
    bool prev_bit;
    bool have_bit;
    uint8_t first_bit;
    uint8_t var_bits;
    uint32_t var_data;
    uint64_t var_data64;
    uint32_t package_1;
    uint32_t package_2;
    uint64_t upper_decode_data;
    bool frame_ready;
} tw_dec_t;

/* ------------------------------------------------------------------ */
/* Protocol constants                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t te_short;
    uint32_t te_long;
    uint32_t te_delta;
    uint8_t min_count_bit_for_found;
} tw_const_t;

static const tw_const_t c_infactory = {500, 2000, 150, 40};
static const tw_const_t c_thermopro_tx4 = {500, 2000, 150, 37};
static const tw_const_t c_nexus_th = {500, 2000, 150, 36};
static const tw_const_t c_gt_wt_02 = {500, 2000, 150, 37};
static const tw_const_t c_gt_wt_03 = {285, 570, 120, 41};
static const tw_const_t c_acurite_606tx = {500, 2000, 150, 32};
static const tw_const_t c_acurite_609txc = {500, 1000, 150, 40};
static const tw_const_t c_acurite_986 = {800, 1750, 50, 40};
static const tw_const_t c_lacrosse_tx = {550, 1300, 120, 40};
static const tw_const_t c_lacrosse_tx141thbv2 = {208, 417, 120, 40};
static const tw_const_t c_oregon2 = {500, 1000, 200, 32};
static const tw_const_t c_oregon3 = {500, 1100, 300, 32};
static const tw_const_t c_acurite_592txr = {200, 400, 90, 56};
static const tw_const_t c_ambient_weather = {500, 1000, 120, 48};
static const tw_const_t c_solight_te44 = {490, 3000, 150, 36};
static const tw_const_t c_auriol_th = {500, 2000, 150, 37};
static const tw_const_t c_oregon_v1 = {1465, 2930, 350, 32};
static const tw_const_t c_tx_8300 = {1940, 3880, 250, 72};
static const tw_const_t c_wendox_w6726 = {1955, 5865, 300, 29};
static const tw_const_t c_auriol_ahfl = {500, 2000, 150, 42};
static const tw_const_t c_kedsum_th = {500, 2000, 150, 42};
static const tw_const_t c_emose601x = {260, 800, 100, 24};
static const tw_const_t c_acurite_5n1 = {200, 400, 90, 64};
static const tw_const_t c_bresser_3ch = {250, 500, 150, 40};
static const tw_const_t c_vauno_en8822c = {500, 1940, 150, 42};
static const tw_const_t c_bl999 = {550, 1850, 500, 36};

#define LACROSSE_TX_GAP 1000u
#define LACROSSE_TX_BIT_SIZE 44u
#define LACROSSE_TX_SUNC_PATTERN 0x0A000000000ull
#define LACROSSE_TX_SUNC_MASK 0x0F000000000ull
#define LACROSSE_TX_MSG_TYPE_TEMP 0x00
#define LACROSSE_TX_MSG_TYPE_HUM 0x0E

#define LACROSSE_TX141TH_BV2_BIT_COUNT 41u

/* ------------------------------------------------------------------ */
/* 1. Infactory                                                         */
/* ------------------------------------------------------------------ */

static void tw_infactory_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

/* Koopmann 0x9, CCITT-4; FP-4; ITU-T G.704 */
static bool tw_infactory_check_crc(const tw_dec_t* s) {
    uint8_t msg[] = {
        (uint8_t)(s->d.decode_data >> 32),
        (uint8_t)(((s->d.decode_data >> 24) & 0x0F) | ((s->d.decode_data & 0x0F) << 4)),
        (uint8_t)(s->d.decode_data >> 16),
        (uint8_t)(s->d.decode_data >> 8),
        (uint8_t)s->d.decode_data};

    uint8_t crc = tw_crc4(msg, 4, 0x13, 0);
    crc ^= (uint8_t)(msg[4] >> 4); /* last nibble is only XORed */
    return (crc == (uint8_t)((s->d.decode_data >> 28) & 0x0F));
}

static void tw_infactory_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)(g->data >> 32);
    g->battery_low = (uint8_t)((g->data >> 26) & 1);
    g->btn = WS_NO_BTN;
    g->temp = TW_F_TO_C(((float)((g->data >> 12) & 0x0FFF) - 900.0f) / 10.0f);
    g->humidity =
        (uint8_t)((((g->data >> 8) & 0x0F) * 10) + ((g->data >> 4) & 0x0F)); /* BCD 'A0'=100% */
    g->channel = (uint8_t)(g->data & 0x03);
}

typedef enum {
    InfactoryStepReset = 0,
    InfactoryStepCheckPreambule,
    InfactoryStepSaveDuration,
    InfactoryStepCheckDuration,
} tw_infactory_step_t;

static void tw_infactory_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case InfactoryStepReset:
        if((level) &&
           (DURATION_DIFF(duration, c_infactory.te_short * 2) < c_infactory.te_delta * 2)) {
            s->d.parser_step = InfactoryStepCheckPreambule;
            s->d.te_last = duration;
            s->header_count = 0;
        }
        break;

    case InfactoryStepCheckPreambule:
        if(level) {
            s->d.te_last = duration;
        } else {
            if((DURATION_DIFF(s->d.te_last, c_infactory.te_short * 2) <
                c_infactory.te_delta * 2) &&
               (DURATION_DIFF(duration, c_infactory.te_short * 2) < c_infactory.te_delta * 2)) {
                /* Found preambule */
                s->header_count++;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_infactory.te_short) < c_infactory.te_delta) &&
                (DURATION_DIFF(duration, c_infactory.te_short * 16) <
                 c_infactory.te_delta * 8)) {
                /* Found syncPrefix */
                if(s->header_count > 3u) {
                    s->d.parser_step = InfactoryStepSaveDuration;
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                }
            } else {
                s->d.parser_step = InfactoryStepReset;
            }
        }
        break;

    case InfactoryStepSaveDuration:
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = InfactoryStepCheckDuration;
        } else {
            s->d.parser_step = InfactoryStepReset;
        }
        break;

    case InfactoryStepCheckDuration:
        if(!level) {
            if(duration >= ((uint32_t)c_infactory.te_short * 30u)) {
                /* Found syncPostfix */
                if((s->d.decode_count_bit == c_infactory.min_count_bit_for_found) &&
                   tw_infactory_check_crc(s)) {
                    s->g.data = s->d.decode_data;
                    s->g.data_count_bit = s->d.decode_count_bit;
                    tw_infactory_remote(s);
                    s->frame_ready = true;
                }
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;
                s->d.parser_step = InfactoryStepReset;
                break;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_infactory.te_short) < c_infactory.te_delta) &&
                (DURATION_DIFF(duration, c_infactory.te_long) < c_infactory.te_delta * 2)) {
                tw_add_bit(&s->d, 0);
                s->d.parser_step = InfactoryStepSaveDuration;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_infactory.te_short) < c_infactory.te_delta) &&
                (DURATION_DIFF(duration, c_infactory.te_long * 2) < c_infactory.te_delta * 4)) {
                tw_add_bit(&s->d, 1);
                s->d.parser_step = InfactoryStepSaveDuration;
            } else {
                s->d.parser_step = InfactoryStepReset;
            }
        } else {
            s->d.parser_step = InfactoryStepReset;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 2. ThermoPRO TX4                                                     */
/* ------------------------------------------------------------------ */

#define THERMO_PRO_TX4_TYPE_1 0b1001
#define THERMO_PRO_TX4_TYPE_2 0b0110

static void tw_thermopro_tx4_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_thermopro_tx4_check(const tw_dec_t* s) {
    uint8_t type = (uint8_t)(s->d.decode_data >> 33);
    return (type == THERMO_PRO_TX4_TYPE_1) || (type == THERMO_PRO_TX4_TYPE_2);
}

static void tw_thermopro_tx4_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)((g->data >> 25) & 0xFF);
    g->battery_low = (uint8_t)((g->data >> 24) & 1);
    g->btn = (uint8_t)((g->data >> 23) & 1);
    g->channel = (uint8_t)(((g->data >> 21) & 0x03) + 1);

    if(!((g->data >> 20) & 1)) {
        g->temp = (float)((g->data >> 9) & 0x07FF) / 10.0f;
    } else {
        g->temp = (float)((~(g->data >> 9) & 0x07FF) + 1) / -10.0f;
    }

    g->humidity = (uint8_t)((g->data >> 1) & 0xFF);
}

typedef enum {
    ThermoStepReset = 0,
    ThermoStepSaveDuration,
    ThermoStepCheckDuration,
} tw_thermo_step_t;

static void tw_thermopro_tx4_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case ThermoStepReset:
        if((!level) &&
           (DURATION_DIFF(duration, c_thermopro_tx4.te_short * 18) <
            c_thermopro_tx4.te_delta * 10)) {
            /* Found sync */
            s->d.parser_step = ThermoStepSaveDuration;
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;
        }
        break;

    case ThermoStepSaveDuration:
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = ThermoStepCheckDuration;
        } else {
            s->d.parser_step = ThermoStepReset;
        }
        break;

    case ThermoStepCheckDuration:
        if(!level) {
            if(DURATION_DIFF(duration, c_thermopro_tx4.te_short * 18) <
               c_thermopro_tx4.te_delta * 10) {
                /* Found sync */
                s->d.parser_step = ThermoStepReset;
                if((s->d.decode_count_bit == c_thermopro_tx4.min_count_bit_for_found) &&
                   tw_thermopro_tx4_check(s)) {
                    s->g.data = s->d.decode_data;
                    s->g.data_count_bit = s->d.decode_count_bit;
                    tw_thermopro_tx4_remote(s);
                    s->frame_ready = true;
                    s->d.parser_step = ThermoStepCheckDuration;
                }
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;

                break;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_thermopro_tx4.te_short) <
                 c_thermopro_tx4.te_delta) &&
                (DURATION_DIFF(duration, c_thermopro_tx4.te_long) <
                 c_thermopro_tx4.te_delta * 2)) {
                tw_add_bit(&s->d, 0);
                s->d.parser_step = ThermoStepSaveDuration;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_thermopro_tx4.te_short) <
                 c_thermopro_tx4.te_delta) &&
                (DURATION_DIFF(duration, c_thermopro_tx4.te_long * 2) <
                 c_thermopro_tx4.te_delta * 4)) {
                tw_add_bit(&s->d, 1);
                s->d.parser_step = ThermoStepSaveDuration;
            } else {
                s->d.parser_step = ThermoStepReset;
            }
        } else {
            s->d.parser_step = ThermoStepReset;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 3. Nexus TH                                                          */
/* ------------------------------------------------------------------ */

#define NEXUS_TH_CONST_DATA 0b1111

static void tw_nexus_th_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_nexus_th_check(const tw_dec_t* s) {
    uint8_t type = (uint8_t)((s->d.decode_data >> 8) & 0x0F);
    if((type == NEXUS_TH_CONST_DATA) && ((s->d.decode_data >> 4) != 0xffffffff)) {
        return true;
    }
    return false;
}

static void tw_nexus_th_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)((g->data >> 28) & 0xFF);
    g->battery_low = (uint8_t)(!((g->data >> 27) & 1));
    g->channel = (uint8_t)(((g->data >> 24) & 0x03) + 1);
    g->btn = WS_NO_BTN;
    if(!((g->data >> 23) & 1)) {
        g->temp = (float)((g->data >> 12) & 0x07FF) / 10.0f;
    } else {
        g->temp = (float)((~(g->data >> 12) & 0x07FF) + 1) / -10.0f;
    }

    g->humidity = (uint8_t)(g->data & 0xFF);
    if(g->humidity > 95u) {
        g->humidity = 95;
    } else if(g->humidity < 20u) {
        g->humidity = 20;
    }
}

static void tw_nexus_th_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((!level) &&
           (DURATION_DIFF(duration, c_nexus_th.te_short * 8) < c_nexus_th.te_delta * 4)) {
            /* Found sync */
            s->d.parser_step = 1; /* SaveDuration */
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;
        }
        break;

    case 1: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 2; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 2: /* CheckDuration */
        if(!level) {
            if(DURATION_DIFF(duration, c_nexus_th.te_short * 8) < c_nexus_th.te_delta * 4) {
                /* Found sync */
                s->d.parser_step = 0;
                if((s->d.decode_count_bit == c_nexus_th.min_count_bit_for_found) &&
                   tw_nexus_th_check(s)) {
                    s->g.data = s->d.decode_data;
                    s->g.data_count_bit = s->d.decode_count_bit;
                    tw_nexus_th_remote(s);
                    s->frame_ready = true;
                    s->d.parser_step = 2;
                }
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;

                break;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_nexus_th.te_short) < c_nexus_th.te_delta) &&
                (DURATION_DIFF(duration, c_nexus_th.te_short * 2) < c_nexus_th.te_delta * 2)) {
                tw_add_bit(&s->d, 0);
                s->d.parser_step = 1;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_nexus_th.te_short) < c_nexus_th.te_delta) &&
                (DURATION_DIFF(duration, c_nexus_th.te_short * 4) < c_nexus_th.te_delta * 4)) {
                tw_add_bit(&s->d, 1);
                s->d.parser_step = 1;
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 4. GT-WT02                                                           */
/* ------------------------------------------------------------------ */

static void tw_gt_wt_02_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_gt_wt_02_check(const tw_dec_t* s) {
    if(!s->d.decode_data) return false;
    uint8_t sum = (uint8_t)((s->d.decode_data >> 5) & 0xe);
    uint64_t temp_data = s->d.decode_data >> 9;
    for(uint8_t i = 0; i < 7; i++) {
        sum = (uint8_t)(sum + ((temp_data >> (uint8_t)(i * 4)) & 0xF));
    }
    return ((uint8_t)(s->d.decode_data & 0x3F) == (uint8_t)(sum & 0x3F));
}

static void tw_gt_wt_02_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)((g->data >> 29) & 0xFF);
    g->battery_low = (uint8_t)((g->data >> 28) & 1);
    g->btn = (uint8_t)((g->data >> 27) & 1);
    g->channel = (uint8_t)(((g->data >> 25) & 0x3) + 1);

    if(!((g->data >> 24) & 1)) {
        g->temp = (float)((g->data >> 13) & 0x07FF) / 10.0f;
    } else {
        g->temp = (float)((~(g->data >> 13) & 0x07FF) + 1) / -10.0f;
    }

    g->humidity = (uint8_t)((g->data >> 6) & 0x7F);
    if(g->humidity <= 10u) { /* actually the sensors sends 10 below working range of 20% */
        g->humidity = 0;
    } else if(g->humidity > 90u) { /* actually the sensors sends 110 above working range of 90% */
        g->humidity = 100;
    }
}

static void tw_gt_wt_02_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((!level) &&
           (DURATION_DIFF(duration, c_gt_wt_02.te_short * 18) < c_gt_wt_02.te_delta * 8)) {
            /* Found syncPrefix */
            s->d.parser_step = 1; /* SaveDuration */
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;
        }
        break;

    case 1: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 2; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 2: /* CheckDuration */
        if(!level) {
            if(DURATION_DIFF(s->d.te_last, c_gt_wt_02.te_short) < c_gt_wt_02.te_delta) {
                if(DURATION_DIFF(duration, c_gt_wt_02.te_short * 18) <
                   c_gt_wt_02.te_delta * 8) {
                    /* Found syncPostfix */
                    s->d.parser_step = 0;
                    if((s->d.decode_count_bit == c_gt_wt_02.min_count_bit_for_found) &&
                       tw_gt_wt_02_check(s)) {
                        s->g.data = s->d.decode_data;
                        s->g.data_count_bit = s->d.decode_count_bit;
                        tw_gt_wt_02_remote(s);
                        s->frame_ready = true;
                    } else if(s->d.decode_count_bit == 1u) {
                        s->d.parser_step = 1; /* SaveDuration */
                    }
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                } else if(
                    DURATION_DIFF(duration, c_gt_wt_02.te_long) < c_gt_wt_02.te_delta * 2) {
                    tw_add_bit(&s->d, 0);
                    s->d.parser_step = 1;
                } else if(
                    DURATION_DIFF(duration, c_gt_wt_02.te_long * 2) <
                    c_gt_wt_02.te_delta * 4) {
                    tw_add_bit(&s->d, 1);
                    s->d.parser_step = 1;
                } else {
                    s->d.parser_step = 0;
                }
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 5. GT-WT03                                                           */
/* ------------------------------------------------------------------ */

static void tw_gt_wt_03_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
    s->header_count = 0;
}

static bool tw_gt_wt_03_check_crc(const tw_dec_t* s) {
    uint8_t msg[] = {
        (uint8_t)(s->d.decode_data >> 33),
        (uint8_t)(s->d.decode_data >> 25),
        (uint8_t)(s->d.decode_data >> 17),
        (uint8_t)(s->d.decode_data >> 9)};

    uint8_t sum = 0;
    for(unsigned k = 0; k < sizeof(msg); ++k) {
        uint8_t data = msg[k];
        uint16_t key = 0x3100;
        for(int i = 7; i >= 0; --i) {
            /* XOR key into sum if data bit is set */
            if((data >> i) & 1) sum = (uint8_t)(sum ^ (key & 0xff));
            /* roll the key right */
            key = (uint16_t)(key >> 1);
        }
    }
    return ((sum ^ (uint8_t)((s->d.decode_data >> 1) & 0xFF)) == 0x2D);
}

static void tw_gt_wt_03_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)(g->data >> 33);
    g->humidity = (uint8_t)((g->data >> 25) & 0xFF);

    if(g->humidity <= 10u) {
        g->humidity = 0;
    } else if(g->humidity > 95u) {
        g->humidity = 100;
    }

    g->battery_low = (uint8_t)((g->data >> 24) & 1);
    g->btn = (uint8_t)((g->data >> 23) & 1);
    g->channel = (uint8_t)(((g->data >> 21) & 0x03) + 1);

    if(!((g->data >> 20) & 1)) {
        g->temp = (float)((g->data >> 9) & 0x07FF) / 10.0f;
    } else {
        g->temp = (float)((~(g->data >> 9) & 0x07FF) + 1) / -10.0f;
    }
}

static void tw_gt_wt_03_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((level) && (DURATION_DIFF(duration, c_gt_wt_03.te_short * 3) < c_gt_wt_03.te_delta * 2)) {
            s->d.parser_step = 1; /* CheckPreambule */
            s->d.te_last = duration;
            s->header_count = 0;
        }
        break;

    case 1: /* CheckPreambule */
        if(level) {
            s->d.te_last = duration;
        } else {
            if((DURATION_DIFF(s->d.te_last, c_gt_wt_03.te_short * 3) < c_gt_wt_03.te_delta * 2) &&
               (DURATION_DIFF(duration, c_gt_wt_03.te_short * 3) < c_gt_wt_03.te_delta * 2)) {
                /* Found preambule */
                s->header_count++;
            } else if(s->header_count == 4u) {
                if((DURATION_DIFF(s->d.te_last, c_gt_wt_03.te_short) < c_gt_wt_03.te_delta) &&
                   (DURATION_DIFF(duration, c_gt_wt_03.te_long) < c_gt_wt_03.te_delta)) {
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                    tw_add_bit(&s->d, 0);
                    s->d.parser_step = 2; /* SaveDuration */
                } else if(
                    (DURATION_DIFF(s->d.te_last, c_gt_wt_03.te_long) < c_gt_wt_03.te_delta) &&
                    (DURATION_DIFF(duration, c_gt_wt_03.te_short) < c_gt_wt_03.te_delta)) {
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                    tw_add_bit(&s->d, 1);
                    s->d.parser_step = 2;
                } else {
                    s->d.parser_step = 0;
                }
            } else {
                s->d.parser_step = 0;
            }
        }
        break;

    case 2: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 3; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 3: /* CheckDuration */
        if(!level) {
            if(((DURATION_DIFF(s->d.te_last, c_gt_wt_03.te_short * 3) < c_gt_wt_03.te_delta * 2) &&
                (DURATION_DIFF(duration, c_gt_wt_03.te_short * 3) < c_gt_wt_03.te_delta * 2))) {
                if((s->d.decode_count_bit == c_gt_wt_03.min_count_bit_for_found) &&
                   tw_gt_wt_03_check_crc(s)) {
                    s->g.data = s->d.decode_data;
                    s->g.data_count_bit = s->d.decode_count_bit;
                    tw_gt_wt_03_remote(s);
                    s->frame_ready = true;
                }
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;
                s->header_count = 1;
                s->d.parser_step = 1; /* CheckPreambule */
                break;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_gt_wt_03.te_short) < c_gt_wt_03.te_delta) &&
                (DURATION_DIFF(duration, c_gt_wt_03.te_long) < c_gt_wt_03.te_delta)) {
                tw_add_bit(&s->d, 0);
                s->d.parser_step = 2;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_gt_wt_03.te_long) < c_gt_wt_03.te_delta) &&
                (DURATION_DIFF(duration, c_gt_wt_03.te_short) < c_gt_wt_03.te_delta)) {
                tw_add_bit(&s->d, 1);
                s->d.parser_step = 2;
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 6. Acurite 606TX                                                     */
/* ------------------------------------------------------------------ */

static void tw_acurite_606tx_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_acurite_606tx_check(const tw_dec_t* s) {
    if(!s->d.decode_data) return false;
    uint8_t msg[] = {
        (uint8_t)(s->d.decode_data >> 24),
        (uint8_t)(s->d.decode_data >> 16),
        (uint8_t)(s->d.decode_data >> 8)};

    uint8_t crc = tw_lfsr_digest8(msg, 3, 0x98, 0xF1);
    return (crc == (uint8_t)(s->d.decode_data & 0xFF));
}

static void tw_acurite_606tx_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)((g->data >> 24) & 0xFF);
    g->battery_low = (uint8_t)((g->data >> 23) & 1);

    g->channel = WS_NO_CHANNEL;

    if(!((g->data >> 19) & 1)) {
        g->temp = (float)((g->data >> 8) & 0x07FF) / 10.0f;
    } else {
        g->temp = (float)((~(g->data >> 8) & 0x07FF) + 1) / -10.0f;
    }
    g->btn = WS_NO_BTN;
    g->humidity = WS_NO_HUMIDITY;
}

static void tw_acurite_606tx_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((!level) &&
           (DURATION_DIFF(duration, c_acurite_606tx.te_short * 17) <
            c_acurite_606tx.te_delta * 8)) {
            /* Found syncPrefix */
            s->d.parser_step = 1; /* SaveDuration */
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;
        }
        break;

    case 1: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 2; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 2: /* CheckDuration */
        if(!level) {
            if(DURATION_DIFF(s->d.te_last, c_acurite_606tx.te_short) < c_acurite_606tx.te_delta) {
                if((DURATION_DIFF(duration, c_acurite_606tx.te_short) <
                    c_acurite_606tx.te_delta) ||
                   (duration > c_acurite_606tx.te_long * 3u)) {
                    /* Found syncPostfix */
                    s->d.parser_step = 0;
                    if((s->d.decode_count_bit == c_acurite_606tx.min_count_bit_for_found) &&
                       tw_acurite_606tx_check(s)) {
                        s->g.data = s->d.decode_data;
                        s->g.data_count_bit = s->d.decode_count_bit;
                        tw_acurite_606tx_remote(s);
                        s->frame_ready = true;
                    }
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                } else if(
                    DURATION_DIFF(duration, c_acurite_606tx.te_long) <
                    c_acurite_606tx.te_delta * 2) {
                    tw_add_bit(&s->d, 0);
                    s->d.parser_step = 1;
                } else if(
                    DURATION_DIFF(duration, c_acurite_606tx.te_long * 2) <
                    c_acurite_606tx.te_delta * 4) {
                    tw_add_bit(&s->d, 1);
                    s->d.parser_step = 1;
                } else {
                    s->d.parser_step = 0;
                }
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 7. Acurite 609TXC                                                    */
/* ------------------------------------------------------------------ */

static void tw_acurite_609txc_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_acurite_609txc_check(const tw_dec_t* s) {
    if(!s->d.decode_data) return false;
    uint8_t crc = (uint8_t)((uint8_t)(s->d.decode_data >> 32) +
                            (uint8_t)(s->d.decode_data >> 24) +
                            (uint8_t)(s->d.decode_data >> 16) + (uint8_t)(s->d.decode_data >> 8));
    return (crc == (uint8_t)(s->d.decode_data & 0xFF));
}

static void tw_acurite_609txc_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)((g->data >> 32) & 0xFF);
    g->battery_low = (uint8_t)((g->data >> 31) & 1);

    g->channel = WS_NO_CHANNEL;

    /* Temperature in Celsius is encoded as a 12 bit integer value
     * multiplied by 10 using the 4th - 6th nybbles (bytes 1 & 2)
     * negative values are recovered by sign extend from int16_t. */
    uint16_t temp_raw_u = (uint16_t)(((g->data >> 12) & 0xf000) | ((g->data >> 16) << 4));
    int16_t temp_raw = (int16_t)temp_raw_u;
    g->temp = (float)(temp_raw >> 4) * 0.1f;
    g->humidity = (uint8_t)((g->data >> 8) & 0xff);
    g->btn = WS_NO_BTN;
}

static void tw_acurite_609txc_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((!level) &&
           (DURATION_DIFF(duration, c_acurite_609txc.te_short * 17) <
            c_acurite_609txc.te_delta * 8)) {
            /* Found syncPrefix */
            s->d.parser_step = 1;
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;
        }
        break;

    case 1: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 2;
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 2: /* CheckDuration */
        if(!level) {
            if(DURATION_DIFF(s->d.te_last, c_acurite_609txc.te_short) <
               c_acurite_609txc.te_delta) {
                if((DURATION_DIFF(duration, c_acurite_609txc.te_short) <
                    c_acurite_609txc.te_delta) ||
                   (duration > c_acurite_609txc.te_long * 3u)) {
                    /* Found syncPostfix */
                    s->d.parser_step = 0;
                    if((s->d.decode_count_bit == c_acurite_609txc.min_count_bit_for_found) &&
                       tw_acurite_609txc_check(s)) {
                        s->g.data = s->d.decode_data;
                        s->g.data_count_bit = s->d.decode_count_bit;
                        tw_acurite_609txc_remote(s);
                        s->frame_ready = true;
                    }
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                } else if(
                    DURATION_DIFF(duration, c_acurite_609txc.te_long) <
                    c_acurite_609txc.te_delta * 2) {
                    tw_add_bit(&s->d, 0);
                    s->d.parser_step = 1;
                } else if(
                    DURATION_DIFF(duration, c_acurite_609txc.te_long * 2) <
                    c_acurite_609txc.te_delta * 4) {
                    tw_add_bit(&s->d, 1);
                    s->d.parser_step = 1;
                } else {
                    s->d.parser_step = 0;
                }
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 8. Acurite 986                                                       */
/* ------------------------------------------------------------------ */

static void tw_acurite_986_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_acurite_986_check(const tw_dec_t* s) {
    if(!s->d.decode_data) return false;
    uint8_t msg[] = {
        (uint8_t)(s->d.decode_data >> 32),
        (uint8_t)(s->d.decode_data >> 24),
        (uint8_t)(s->d.decode_data >> 16),
        (uint8_t)(s->d.decode_data >> 8)};

    uint8_t crc = tw_crc8(msg, 4, 0x07, 0x00);
    return (crc == (uint8_t)(s->d.decode_data & 0xFF));
}

static void tw_acurite_986_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    int temp;

    g->id = (uint32_t)tw_reverse_key(g->data >> 24, 8);
    g->id = (g->id << 8) | (uint32_t)tw_reverse_key(g->data >> 16, 8);
    g->battery_low = (uint8_t)((g->data >> 14) & 1);
    g->channel = (uint8_t)(((g->data >> 15) & 1) + 1);

    temp = (int)tw_reverse_key(g->data >> 32, 8);
    if(temp & 0x80) {
        temp = -(temp & 0x7F);
    }
    g->temp = TW_F_TO_C((float)temp);
    g->btn = WS_NO_BTN;
    g->humidity = WS_NO_HUMIDITY;
}

static void tw_acurite_986_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((!level) && (DURATION_DIFF(duration, c_acurite_986.te_long) <
                        (uint32_t)c_acurite_986.te_delta * 15u)) {
            /* Found 1st sync bit */
            s->d.parser_step = 1; /* Sync1 */
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;
        }
        break;

    case 1: /* Sync1 */
    case 2: /* Sync2 */
    case 3: /* Sync3 */
        if(DURATION_DIFF(duration, c_acurite_986.te_long) < (uint32_t)c_acurite_986.te_delta * 15u) {
            if(!level) {
                s->d.parser_step = s->d.parser_step + 1u;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 4: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 5; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 5: /* CheckDuration */
        if(!level) {
            if(DURATION_DIFF(duration, c_acurite_986.te_short) <
               (uint32_t)c_acurite_986.te_delta * 10u) {
                if(duration < c_acurite_986.te_short) {
                    tw_add_bit(&s->d, 0);
                    s->d.parser_step = 4;
                } else {
                    tw_add_bit(&s->d, 1);
                    s->d.parser_step = 4;
                }
            } else {
                /* Found syncPostfix */
                s->d.parser_step = 0;
                if((s->d.decode_count_bit == c_acurite_986.min_count_bit_for_found) &&
                   tw_acurite_986_check(s)) {
                    s->g.data = s->d.decode_data;
                    s->g.data_count_bit = s->d.decode_count_bit;
                    tw_acurite_986_remote(s);
                    s->frame_ready = true;
                }
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 9. LaCrosse TX                                                       */
/* ------------------------------------------------------------------ */

static void tw_lacrosse_tx_reset(tw_dec_t* s) {
    s->header_count = 0;
    s->d.parser_step = 0;
}

static bool tw_lacrosse_tx_check_crc(const tw_dec_t* s) {
    if(!s->d.decode_data) return false;
    uint8_t msg[] = {
        (uint8_t)((s->d.decode_data >> 36) & 0x0F),
        (uint8_t)((s->d.decode_data >> 32) & 0x0F),
        (uint8_t)((s->d.decode_data >> 28) & 0x0F),
        (uint8_t)((s->d.decode_data >> 24) & 0x0F),
        (uint8_t)((s->d.decode_data >> 20) & 0x0F),
        (uint8_t)((s->d.decode_data >> 16) & 0x0F),
        (uint8_t)((s->d.decode_data >> 12) & 0x0F),
        (uint8_t)((s->d.decode_data >> 8) & 0x0F),
        (uint8_t)((s->d.decode_data >> 4) & 0x0F)};

    uint8_t crc = tw_add_bytes(msg, 9);
    return ((crc & 0x0F) == (uint8_t)(s->d.decode_data & 0x0F));
}

static void tw_lacrosse_tx_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    uint8_t msg_type = (uint8_t)((g->data >> 32) & 0x0F);
    g->id = (uint32_t)((((g->data >> 28) & 0x0F) << 3) | (((g->data >> 24) & 0x0F) >> 1));

    float msg_value = (float)((g->data >> 20) & 0x0F) * 10.0f + (float)((g->data >> 16) & 0x0F) +
                      (float)((g->data >> 12) & 0x0F) * 0.1f;

    if(msg_type == LACROSSE_TX_MSG_TYPE_TEMP) {
        g->temp = msg_value - 50.0f;
        g->humidity = WS_NO_HUMIDITY;
    } else if(msg_type == LACROSSE_TX_MSG_TYPE_HUM) {
        g->humidity = (uint8_t)msg_value;
    } else {
        /* Reference crashes on an incorrect msg_type; both reportable types
         * are decoded, anything else is ignored here. */
        return;
    }

    g->btn = WS_NO_BTN;
    g->battery_low = WS_NO_BATT;
    g->channel = WS_NO_CHANNEL;
}

static void tw_lacrosse_tx_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((!level) && (DURATION_DIFF(duration, LACROSSE_TX_GAP) < c_lacrosse_tx.te_delta * 2)) {
            s->d.parser_step = 1; /* CheckPreambule */
            s->header_count = 0;
        }
        break;

    case 1: /* CheckPreambule */
        if(level) {
            if((DURATION_DIFF(duration, c_lacrosse_tx.te_short) < c_lacrosse_tx.te_delta) &&
               (s->header_count > 1u)) {
                s->d.parser_step = 3; /* CheckDuration */
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;
                s->d.te_last = duration;
            } else if(duration > c_lacrosse_tx.te_long * 2u) {
                s->d.parser_step = 0;
            }
        } else {
            if(DURATION_DIFF(duration, LACROSSE_TX_GAP) < c_lacrosse_tx.te_delta * 2) {
                s->d.te_last = duration;
                s->header_count++;
            } else {
                s->d.parser_step = 0;
            }
        }
        break;

    case 2: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 3; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 3: /* CheckDuration */
        if(!level) {
            if(duration > LACROSSE_TX_GAP * 3u) {
                if(DURATION_DIFF(s->d.te_last, c_lacrosse_tx.te_short) < c_lacrosse_tx.te_delta) {
                    tw_add_bit(&s->d, 1);
                    s->d.parser_step = 2; /* SaveDuration */
                } else if(
                    DURATION_DIFF(s->d.te_last, c_lacrosse_tx.te_long) < c_lacrosse_tx.te_delta) {
                    tw_add_bit(&s->d, 0);
                    s->d.parser_step = 2;
                }
                if((s->d.decode_data & LACROSSE_TX_SUNC_MASK) == LACROSSE_TX_SUNC_PATTERN) {
                    if(tw_lacrosse_tx_check_crc(s)) {
                        s->g.data = s->d.decode_data;
                        s->g.data_count_bit = LACROSSE_TX_BIT_SIZE;
                        tw_lacrosse_tx_remote(s);
                        s->frame_ready = true;
                    }
                }

                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;
                s->header_count = 0;
                s->d.parser_step = 0;
                break;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_lacrosse_tx.te_short) < c_lacrosse_tx.te_delta) &&
                (DURATION_DIFF(duration, LACROSSE_TX_GAP) < c_lacrosse_tx.te_delta * 2)) {
                tw_add_bit(&s->d, 1);
                s->d.parser_step = 2;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_lacrosse_tx.te_long) < c_lacrosse_tx.te_delta) &&
                (DURATION_DIFF(duration, LACROSSE_TX_GAP) < c_lacrosse_tx.te_delta * 2)) {
                tw_add_bit(&s->d, 0);
                s->d.parser_step = 2;
            } else {
                s->d.parser_step = 0;
            }

        } else {
            s->d.parser_step = 0;
        }

        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 10. LaCrosse TX141THBv2                                              */
/* ------------------------------------------------------------------ */

static void tw_lacrosse_tx141thbv2_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_lacrosse_tx141thbv2_check_crc(const tw_dec_t* s) {
    if(!s->d.decode_data) return false;
    uint64_t data = s->d.decode_data;
    if(s->d.decode_count_bit == LACROSSE_TX141TH_BV2_BIT_COUNT) {
        data >>= 1;
    }
    uint8_t msg[] = {
        (uint8_t)(data >> 32), (uint8_t)(data >> 24), (uint8_t)(data >> 16), (uint8_t)(data >> 8)};

    uint8_t crc = tw_lfsr_digest8_reflect(msg, 4, 0x31, 0xF4);
    return (crc == (uint8_t)(data & 0xFF));
}

static void tw_lacrosse_tx141thbv2_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    uint64_t data = g->data;
    if(g->data_count_bit == LACROSSE_TX141TH_BV2_BIT_COUNT) {
        data >>= 1;
    }
    g->id = (uint32_t)(data >> 32);
    g->battery_low = (uint8_t)((data >> 31) & 1);
    g->btn = (uint8_t)((data >> 30) & 1);
    g->channel = (uint8_t)(((data >> 28) & 0x03) + 1);
    g->temp = ((float)((data >> 16) & 0x0FFF) - 500.0f) / 10.0f;
    g->humidity = (uint8_t)((data >> 8) & 0xFF);
}

/* Returns true when the (te_last, te_current) pair forms a valid bit */
static bool tw_lacrosse_tx141thbv2_add_bit(tw_dec_t* s, uint32_t te_last, uint32_t te_current) {
    bool ret = false;
    if(DURATION_DIFF(
           te_last + te_current,
           c_lacrosse_tx141thbv2.te_short + c_lacrosse_tx141thbv2.te_long) <
       c_lacrosse_tx141thbv2.te_delta * 2u) {
        if(te_last > te_current) {
            tw_add_bit(&s->d, 1);
        } else {
            tw_add_bit(&s->d, 0);
        }
        ret = true;
    }

    return ret;
}

static void tw_lacrosse_tx141thbv2_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((level) &&
           (DURATION_DIFF(duration, c_lacrosse_tx141thbv2.te_short * 4) <
            c_lacrosse_tx141thbv2.te_delta * 2)) {
            s->d.parser_step = 1; /* CheckPreambule */
            s->d.te_last = duration;
            s->header_count = 0;
        }
        break;

    case 1: /* CheckPreambule */
        if(level) {
            s->d.te_last = duration;
        } else {
            if((DURATION_DIFF(s->d.te_last, c_lacrosse_tx141thbv2.te_short * 4) <
                c_lacrosse_tx141thbv2.te_delta * 2) &&
               (DURATION_DIFF(duration, c_lacrosse_tx141thbv2.te_short * 4) <
                c_lacrosse_tx141thbv2.te_delta * 2)) {
                /* Found preambule */
                s->header_count++;
            } else if(s->header_count == 4u) {
                if(tw_lacrosse_tx141thbv2_add_bit(s, s->d.te_last, duration)) {
                    s->d.decode_data = s->d.decode_data & 1;
                    s->d.decode_count_bit = 1;
                    s->d.parser_step = 2; /* SaveDuration */
                } else {
                    s->d.parser_step = 0;
                }
            } else {
                s->d.parser_step = 0;
            }
        }
        break;

    case 2: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 3; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 3: /* CheckDuration */
        if(!level) {
            if(((DURATION_DIFF(s->d.te_last, c_lacrosse_tx141thbv2.te_short * 3) <
                 c_lacrosse_tx141thbv2.te_delta * 2) &&
                (DURATION_DIFF(duration, c_lacrosse_tx141thbv2.te_short * 4) <
                 c_lacrosse_tx141thbv2.te_delta * 2))) {
                if((s->d.decode_count_bit == c_lacrosse_tx141thbv2.min_count_bit_for_found) ||
                   (s->d.decode_count_bit == LACROSSE_TX141TH_BV2_BIT_COUNT)) {
                    if(tw_lacrosse_tx141thbv2_check_crc(s)) {
                        s->g.data = s->d.decode_data;
                        s->g.data_count_bit = s->d.decode_count_bit;
                        tw_lacrosse_tx141thbv2_remote(s);
                        s->frame_ready = true;
                    }
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                    s->header_count = 1;
                    s->d.parser_step = 1; /* CheckPreambule */
                    break;
                }
            } else if(tw_lacrosse_tx141thbv2_add_bit(s, s->d.te_last, duration)) {
                s->d.parser_step = 2; /* SaveDuration */
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 11. Oregon2                                                          */
/* ------------------------------------------------------------------ */

#define OREGON2_PREAMBLE_BITS 19u
#define OREGON2_PREAMBLE_MASK 0b1111111111111111111ull
#define OREGON2_SENSOR_ID(d) (((d) >> 16) & 0xFFFF)
#define OREGON2_CHECKSUM_BITS 8u

/* 15 ones + 0101 (inverted A) */
#define OREGON2_PREAMBLE 0b1111111111111110101ull

/* bit indicating the low battery */
#define OREGON2_FLAG_BAT_LOW 0x4

/* Sensors ID */
#define ID_THGR122N 0x1d20
#define ID_THR228N 0xec40
#define ID_RTHN129_1 0x0cd3
#define ID_RTHN129_2 0xacd3
#define ID_RTHN129_3 0xbcd3
#define ID_RTHN129_4 0xccd3
#define ID_RTHN129_5 0xdcd3

static void tw_oregon2_reset(tw_dec_t* s) {
    s->d.parser_step = 0; /* Reset */
    s->d.decode_data = 0;
    s->d.decode_count_bit = 0;
    tw_manchester_advance(
        s->manchester_state, TwManchesterEventReset, &s->manchester_state, NULL);
    s->have_bit = false;
    s->var_data = 0;
    s->var_bits = 0;
}

/* Alloc-time init: Flipper zeroes these fields in ws_protocol_decoder_oregon2_alloc */
static void tw_oregon2_init(tw_dec_t* s) {
    s->manchester_state = TwManchesterStateMid1;
    s->g.humidity = WS_NO_HUMIDITY;
    s->g.temp = WS_NO_TEMPERATURE;
    s->g.btn = WS_NO_BTN;
    s->g.channel = WS_NO_CHANNEL;
    s->g.battery_low = WS_NO_BATT;
    s->g.id = WS_NO_ID;
    tw_oregon2_reset(s);
}

static tw_manchester_event_t tw_oregon2_event(bool level, uint32_t duration) {
    bool is_long = false;

    if(DURATION_DIFF(duration, c_oregon2.te_long) < c_oregon2.te_delta) {
        is_long = true;
    } else if(DURATION_DIFF(duration, c_oregon2.te_short) < c_oregon2.te_delta) {
        is_long = false;
    } else {
        return TwManchesterEventReset;
    }

    if(level) {
        return is_long ? TwManchesterEventLongHigh : TwManchesterEventShortHigh;
    } else {
        return is_long ? TwManchesterEventLongLow : TwManchesterEventShortLow;
    }
}

/* From sensor id code return amount of bits in variable section */
static uint8_t tw_oregon2_sensor_id_var_bits(uint16_t sensor_id) {
    switch(sensor_id) {
    case ID_THR228N:
    case ID_RTHN129_1:
    case ID_RTHN129_2:
    case ID_RTHN129_3:
    case ID_RTHN129_4:
    case ID_RTHN129_5:
        return 16;
    case ID_THGR122N:
        return 24;
    default:
        return 0;
    }
}

static void tw_oregon2_decode_const_data(tw_generic_t* ws_block) {
    ws_block->id = (uint32_t)OREGON2_SENSOR_ID(ws_block->data);

    uint8_t ch_bits = (uint8_t)((ws_block->data >> 12) & 0xF);
    ws_block->channel = 1;
    while(ch_bits > 1u) {
        ws_block->channel++;
        ch_bits >>= 1;
    }

    ws_block->battery_low = (ws_block->data & OREGON2_FLAG_BAT_LOW) ? 1 : 0;
}

static uint16_t tw_bcd_decode_short(uint32_t data) {
    return (uint16_t)((data & 0xF) * 10 + ((data >> 4) & 0xF));
}

static float tw_oregon2_decode_temp(uint32_t data) {
    int32_t temp_val;
    temp_val = tw_bcd_decode_short(data >> 4);
    temp_val *= 10;
    temp_val += (int32_t)((data >> 12) & 0xF);
    if(data & 0xF) temp_val = -temp_val;
    return (float)temp_val / 10.0f;
}

static void tw_oregon2_decode_var_data(tw_generic_t* ws_b, uint16_t sensor_id, uint32_t data) {
    switch(sensor_id) {
    case ID_THR228N:
    case ID_RTHN129_1:
    case ID_RTHN129_2:
    case ID_RTHN129_3:
    case ID_RTHN129_4:
    case ID_RTHN129_5:
        ws_b->temp = tw_oregon2_decode_temp(data);
        ws_b->humidity = WS_NO_HUMIDITY;
        return;
    case ID_THGR122N:
        ws_b->humidity = (uint8_t)tw_bcd_decode_short(data);
        ws_b->temp = tw_oregon2_decode_temp(data >> 8);
        return;
    default:
        break;
    }
}

static void tw_oregon2_feed(tw_dec_t* s, bool level, uint32_t duration) {
    /* oregon v2.1 signal is inverted */
    tw_manchester_event_t event = tw_oregon2_event(!level, duration);
    bool data = false;

    /* low-level bit sequence decoding */
    if(event == TwManchesterEventReset) {
        s->d.parser_step = 0; /* Reset */
        s->have_bit = false;
        s->d.decode_data = 0;
        s->d.decode_count_bit = 0;
    }
    if(tw_manchester_advance(s->manchester_state, event, &s->manchester_state, &data)) {
        if(s->have_bit) {
            if(!s->prev_bit && data) {
                tw_add_bit(&s->d, 1);
            } else if(s->prev_bit && !data) {
                tw_add_bit(&s->d, 0);
            } else {
                tw_oregon2_reset(s);
            }
            s->have_bit = false;
        } else {
            s->prev_bit = data;
            s->have_bit = true;
        }
    }

    switch(s->d.parser_step) {
    case 0: /* Reset: waiting for fixed oregon2 preamble */
        if(s->d.decode_count_bit >= OREGON2_PREAMBLE_BITS &&
           ((s->d.decode_data & OREGON2_PREAMBLE_MASK) == OREGON2_PREAMBLE)) {
            s->d.parser_step = 1; /* FoundPreamble */
            s->d.decode_count_bit = 0;
            s->d.decode_data = 0;
        }
        break;
    case 1: /* FoundPreamble: waiting for fixed oregon2 data */
        if(s->d.decode_count_bit == 32u) {
            s->g.data = s->d.decode_data;
            s->g.data_count_bit = s->d.decode_count_bit;
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;

            /* reverse nibbles in decoded data */
            s->g.data = ((s->g.data & 0x55555555ull) << 1) | ((s->g.data & 0xAAAAAAAAull) >> 1);
            s->g.data = ((s->g.data & 0x33333333ull) << 2) | ((s->g.data & 0xCCCCCCCCull) >> 2);

            tw_oregon2_decode_const_data(&s->g);
            s->var_bits = tw_oregon2_sensor_id_var_bits((uint16_t)OREGON2_SENSOR_ID(s->g.data));

            if(!s->var_bits) {
                /* sensor is not supported, stop decoding, but showing the decoded fixed part */
                s->d.parser_step = 0;
                s->frame_ready = true;
            } else {
                s->d.parser_step = 2; /* VarData */
            }
        }
        break;
    case 2: /* VarData: waiting for variable (sensor-specific data) */
        if(s->d.decode_count_bit == (uint8_t)(s->var_bits + OREGON2_CHECKSUM_BITS)) {
            s->var_data = (uint32_t)(s->d.decode_data & 0xFFFFFFFFull);

            /* reverse nibbles in var data */
            s->var_data = ((s->var_data & 0x55555555u) << 1) | ((s->var_data & 0xAAAAAAAAu) >> 1);
            s->var_data = ((s->var_data & 0x33333333u) << 2) | ((s->var_data & 0xCCCCCCCCu) >> 2);

            tw_oregon2_decode_var_data(
                &s->g, (uint16_t)OREGON2_SENSOR_ID(s->g.data), s->var_data >> OREGON2_CHECKSUM_BITS);

            s->d.parser_step = 0;
            s->frame_ready = true;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 12. Oregon3                                                          */
/* ------------------------------------------------------------------ */

#define OREGON3_PREAMBLE_BITS 28u
#define OREGON3_PREAMBLE_MASK 0b1111111111111111111111111111ull
/* 24 ones + 0101 (inverted A) */
#define OREGON3_PREAMBLE 0b1111111111111111111111110101ull

#define OREGON3_FIXED_PART_BITS (16u + 4u + 8u + 4u)
#define OREGON3_SENSOR_ID(d) (((d) >> 16) & 0xFFFF)
#define OREGON3_CHECKSUM_BITS 8u

#define OREGON3_FLAG_BAT_LOW 0x4

/* Sensors ID */
#define ID_THGR221 0xf824

static void tw_oregon3_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
    s->d.decode_data = 0;
    s->d.decode_count_bit = 0;
    tw_manchester_advance(
        s->manchester_state, TwManchesterEventReset, &s->manchester_state, NULL);
    s->prev_bit = false;
    s->var_data64 = 0;
    s->var_bits = 0;
}

static void tw_oregon3_init(tw_dec_t* s) {
    s->manchester_state = TwManchesterStateMid1;
    s->g.humidity = WS_NO_HUMIDITY;
    s->g.temp = WS_NO_TEMPERATURE;
    s->g.btn = WS_NO_BTN;
    s->g.channel = WS_NO_CHANNEL;
    s->g.battery_low = WS_NO_BATT;
    s->g.id = WS_NO_ID;
    s->prev_bit = false;
    tw_oregon3_reset(s);
}

static tw_manchester_event_t tw_oregon3_event(bool level, uint32_t duration) {
    bool is_long = false;

    if(DURATION_DIFF(duration, c_oregon3.te_long) < c_oregon3.te_delta) {
        is_long = true;
    } else if(DURATION_DIFF(duration, c_oregon3.te_short) < c_oregon3.te_delta) {
        is_long = false;
    } else {
        return TwManchesterEventReset;
    }

    if(level) {
        return is_long ? TwManchesterEventLongHigh : TwManchesterEventShortHigh;
    } else {
        return is_long ? TwManchesterEventLongLow : TwManchesterEventShortLow;
    }
}

static uint8_t tw_oregon3_sensor_id_var_bits(uint16_t sensor_id) {
    switch(sensor_id) {
    case ID_THGR221:
        /* nibbles: temp + hum + '0' */
        return (uint8_t)((4 + 2 + 1) * 4);
    default:
        return 0;
    }
}

static void tw_oregon3_decode_const_data(tw_generic_t* ws_block) {
    ws_block->id = (uint32_t)OREGON3_SENSOR_ID(ws_block->data);
    ws_block->channel = (uint8_t)((ws_block->data >> 12) & 0xF);
    ws_block->battery_low = (ws_block->data & OREGON3_FLAG_BAT_LOW) ? 1 : 0;
}

static uint16_t tw_oregon3_bcd_decode_short(uint32_t data) {
    return (uint16_t)((data & 0xF) * 10 + ((data >> 4) & 0xF));
}

static float tw_oregon3_decode_temp(uint32_t data) {
    int32_t temp_val;
    temp_val = tw_oregon3_bcd_decode_short(data >> 4);
    temp_val *= 10;
    temp_val += (int32_t)((data >> 12) & 0xF);
    if(data & 0xF) temp_val = -temp_val;
    return (float)temp_val / 10.0f;
}

static void tw_oregon3_decode_var_data(tw_generic_t* ws_b, uint16_t sensor_id, uint32_t data) {
    switch(sensor_id) {
    case ID_THGR221:
    default:
        ws_b->humidity = (uint8_t)tw_oregon3_bcd_decode_short(data >> 4);
        ws_b->temp = tw_oregon3_decode_temp(data >> 12);
        break;
    }
}

static void tw_oregon3_feed(tw_dec_t* s, bool level, uint32_t duration) {
    /* Oregon v3.0 protocol is inverted */
    tw_manchester_event_t event = tw_oregon3_event(!level, duration);

    /* low-level bit sequence decoding */
    if(event == TwManchesterEventReset) {
        s->d.parser_step = 0;
        s->prev_bit = false;
        s->d.decode_data = 0;
        s->d.decode_count_bit = 0;
    }
    if(tw_manchester_advance(s->manchester_state, event, &s->manchester_state, &s->prev_bit)) {
        tw_add_bit(&s->d, s->prev_bit ? 1 : 0);
    }

    switch(s->d.parser_step) {
    case 0: /* Reset: waiting for fixed oregon3 preamble */
        if(s->d.decode_count_bit >= OREGON3_PREAMBLE_BITS &&
           ((s->d.decode_data & OREGON3_PREAMBLE_MASK) == OREGON3_PREAMBLE)) {
            s->d.parser_step = 1; /* FoundPreamble */
            s->d.decode_count_bit = 0;
            s->d.decode_data = 0;
        }
        break;
    case 1: /* FoundPreamble: waiting for fixed oregon3 data */
        if(s->d.decode_count_bit == OREGON3_FIXED_PART_BITS) {
            s->g.data = s->d.decode_data;
            s->g.data_count_bit = s->d.decode_count_bit;
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;

            /* reverse nibbles in decoded data as oregon v3.0 is LSB first */
            s->g.data = ((s->g.data & 0x55555555ull) << 1) | ((s->g.data & 0xAAAAAAAAull) >> 1);
            s->g.data = ((s->g.data & 0x33333333ull) << 2) | ((s->g.data & 0xCCCCCCCCull) >> 2);

            tw_oregon3_decode_const_data(&s->g);
            s->var_bits = tw_oregon3_sensor_id_var_bits((uint16_t)OREGON3_SENSOR_ID(s->g.data));

            if(!s->var_bits) {
                /* sensor is not supported, stop decoding */
                s->d.parser_step = 0;
            } else {
                s->d.parser_step = 2; /* VarData */
            }
        }
        break;
    case 2: /* VarData: waiting for variable (sensor-specific data) */
        if(s->d.decode_count_bit == (uint8_t)(s->var_bits + OREGON3_CHECKSUM_BITS)) {
            s->var_data64 = s->d.decode_data;

            /* reverse nibbles in var data */
            s->var_data64 = ((s->var_data64 & 0x5555555555555555ull) << 1) |
                            ((s->var_data64 & 0xAAAAAAAAAAAAAAAAull) >> 1);
            s->var_data64 = ((s->var_data64 & 0x3333333333333333ull) << 2) |
                            ((s->var_data64 & 0xCCCCCCCCCCCCCCCCull) >> 2);

            tw_oregon3_decode_var_data(
                &s->g,
                (uint16_t)OREGON3_SENSOR_ID(s->g.data),
                (uint32_t)(s->var_data64 >> OREGON3_CHECKSUM_BITS));

            s->d.parser_step = 0;
            s->frame_ready = true;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 13. Acurite 592TXR                                                   */
/* ------------------------------------------------------------------ */

static void tw_acurite_592txr_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_acurite_592txr_check_crc(const tw_dec_t* s) {
    uint8_t msg[] = {
        (uint8_t)(s->d.decode_data >> 48),
        (uint8_t)(s->d.decode_data >> 40),
        (uint8_t)(s->d.decode_data >> 32),
        (uint8_t)(s->d.decode_data >> 24),
        (uint8_t)(s->d.decode_data >> 16),
        (uint8_t)(s->d.decode_data >> 8)};

    if((tw_add_bytes(msg, 6) == (uint8_t)(s->d.decode_data & 0xFF)) &&
       (!tw_parity_bytes(&msg[2], 4))) {
        return true;
    }
    return false;
}

static void tw_acurite_592txr_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    static const uint8_t channel[] = {3, 0, 2, 1};
    uint8_t channel_raw = (uint8_t)((g->data >> 54) & 0x03);
    g->channel = channel[channel_raw];
    g->id = (uint32_t)((g->data >> 40) & 0x3FFF);
    g->battery_low = (uint8_t)(!((g->data >> 38) & 1));
    g->humidity = (uint8_t)((g->data >> 24) & 0x7F);

    uint16_t temp_raw = (uint16_t)(((g->data >> 9) & 0xF80) | ((g->data >> 8) & 0x7F));
    g->temp = ((float)temp_raw - 1000.0f) / 10.0f;

    g->btn = WS_NO_BTN;
}

static void tw_acurite_592txr_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((level) &&
           (DURATION_DIFF(duration, c_acurite_592txr.te_short * 3) < c_acurite_592txr.te_delta * 2)) {
            s->d.parser_step = 1; /* CheckPreambule */
            s->d.te_last = duration;
            s->header_count = 0;
        }
        break;

    case 1: /* CheckPreambule */
        if(level) {
            s->d.te_last = duration;
        } else {
            if((DURATION_DIFF(s->d.te_last, c_acurite_592txr.te_short * 3) <
                c_acurite_592txr.te_delta * 2) &&
               (DURATION_DIFF(duration, c_acurite_592txr.te_short * 3) <
                c_acurite_592txr.te_delta * 2)) {
                /* Found preambule */
                s->header_count++;
            } else if((s->header_count > 2u) && (s->header_count < 5u)) {
                if((DURATION_DIFF(s->d.te_last, c_acurite_592txr.te_short) <
                    c_acurite_592txr.te_delta) &&
                   (DURATION_DIFF(duration, c_acurite_592txr.te_long) <
                    c_acurite_592txr.te_delta)) {
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                    tw_add_bit(&s->d, 0);
                    s->d.parser_step = 2; /* SaveDuration */
                } else if(
                    (DURATION_DIFF(s->d.te_last, c_acurite_592txr.te_long) <
                     c_acurite_592txr.te_delta) &&
                    (DURATION_DIFF(duration, c_acurite_592txr.te_short) <
                     c_acurite_592txr.te_delta)) {
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                    tw_add_bit(&s->d, 1);
                    s->d.parser_step = 2;
                } else {
                    s->d.parser_step = 0;
                }
            } else {
                s->d.parser_step = 0;
            }
        }
        break;

    case 2: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 3; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 3: /* CheckDuration */
        if(!level) {
            if(duration >= ((uint32_t)c_acurite_592txr.te_short * 5u)) {
                if((s->d.decode_count_bit == c_acurite_592txr.min_count_bit_for_found) &&
                   tw_acurite_592txr_check_crc(s)) {
                    s->g.data = s->d.decode_data;
                    s->g.data_count_bit = s->d.decode_count_bit;
                    tw_acurite_592txr_remote(s);
                    s->frame_ready = true;
                }
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;
                s->d.parser_step = 0;
                break;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_acurite_592txr.te_short) <
                 c_acurite_592txr.te_delta) &&
                (DURATION_DIFF(duration, c_acurite_592txr.te_long) < c_acurite_592txr.te_delta)) {
                tw_add_bit(&s->d, 0);
                s->d.parser_step = 2;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_acurite_592txr.te_long) <
                 c_acurite_592txr.te_delta) &&
                (DURATION_DIFF(duration, c_acurite_592txr.te_short) < c_acurite_592txr.te_delta)) {
                tw_add_bit(&s->d, 1);
                s->d.parser_step = 2;
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 14. Ambient Weather                                                  */
/* ------------------------------------------------------------------ */

#define AMBIENT_WEATHER_PACKET_HEADER_1 0xFFD440000000000ull /* 0xffd45 .. 0xffd46 */
#define AMBIENT_WEATHER_PACKET_HEADER_2 0x001440000000000ull /* 0x00145 .. 0x00146 */
#define AMBIENT_WEATHER_PACKET_HEADER_MASK 0xFFFFC0000000000ull

static void tw_ambient_weather_reset(tw_dec_t* s) {
    tw_manchester_advance(
        s->manchester_state, TwManchesterEventReset, &s->manchester_state, NULL);
}

static void tw_ambient_weather_init(tw_dec_t* s) {
    s->manchester_state = TwManchesterStateMid1;
    tw_ambient_weather_reset(s);
}

static bool tw_ambient_weather_check_crc(const tw_dec_t* s) {
    uint8_t msg[] = {
        (uint8_t)(s->d.decode_data >> 40),
        (uint8_t)(s->d.decode_data >> 32),
        (uint8_t)(s->d.decode_data >> 24),
        (uint8_t)(s->d.decode_data >> 16),
        (uint8_t)(s->d.decode_data >> 8)};

    uint8_t crc = (uint8_t)(tw_lfsr_digest8(msg, 5, 0x98, 0x3e) ^ 0x64);
    return (crc == (uint8_t)(s->d.decode_data & 0xFF));
}

static void tw_ambient_weather_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)((g->data >> 32) & 0xFF);
    g->battery_low = (uint8_t)((g->data >> 31) & 1);
    g->channel = (uint8_t)(((g->data >> 28) & 0x07) + 1);
    g->temp = TW_F_TO_C(((float)((g->data >> 16) & 0x0FFF) - 400.0f) / 10.0f);
    g->humidity = (uint8_t)((g->data >> 8) & 0xFF);
    g->btn = WS_NO_BTN;
}

static void tw_ambient_weather_feed(tw_dec_t* s, bool level, uint32_t duration) {
    tw_manchester_event_t event = TwManchesterEventReset;
    if(!level) {
        if(DURATION_DIFF(duration, c_ambient_weather.te_short) < c_ambient_weather.te_delta) {
            event = TwManchesterEventShortLow;
        } else if(
            DURATION_DIFF(duration, c_ambient_weather.te_long) < c_ambient_weather.te_delta * 2) {
            event = TwManchesterEventLongLow;
        }
    } else {
        if(DURATION_DIFF(duration, c_ambient_weather.te_short) < c_ambient_weather.te_delta) {
            event = TwManchesterEventShortHigh;
        } else if(
            DURATION_DIFF(duration, c_ambient_weather.te_long) < c_ambient_weather.te_delta * 2) {
            event = TwManchesterEventLongHigh;
        }
    }
    if(event != TwManchesterEventReset) {
        bool data = false;
        bool data_ok = tw_manchester_advance(
            s->manchester_state, event, &s->manchester_state, &data);

        if(data_ok) {
            s->d.decode_data = (s->d.decode_data << 1) | (uint8_t)(!data);
        }

        if(((s->d.decode_data & AMBIENT_WEATHER_PACKET_HEADER_MASK) ==
            AMBIENT_WEATHER_PACKET_HEADER_1) ||
           ((s->d.decode_data & AMBIENT_WEATHER_PACKET_HEADER_MASK) ==
            AMBIENT_WEATHER_PACKET_HEADER_2)) {
            if(tw_ambient_weather_check_crc(s)) {
                s->g.data = s->d.decode_data;
                s->g.data_count_bit = c_ambient_weather.min_count_bit_for_found;
                tw_ambient_weather_remote(s);
                s->frame_ready = true;
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;
            }
        }
    } else {
        s->d.decode_data = 0;
        s->d.decode_count_bit = 0;
        tw_manchester_advance(
            s->manchester_state, TwManchesterEventReset, &s->manchester_state, NULL);
    }
}

/* ------------------------------------------------------------------ */
/* 15. Solight TE44                                                     */
/* ------------------------------------------------------------------ */

static void tw_solight_te44_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_solight_te44_check(const tw_dec_t* s) {
    if(!s->d.decode_data) return false;
    if(((s->d.decode_data >> 8) & 0x0f) != 0x0f) return false; /* const not 1111 */

    /* Rubicson CRC check */
    uint8_t msg_rubicson_crc[] = {
        (uint8_t)(s->d.decode_data >> 28),
        (uint8_t)(s->d.decode_data >> 20),
        (uint8_t)(s->d.decode_data >> 12),
        0xf0,
        (uint8_t)((s->d.decode_data & 0xf0) | (s->d.decode_data & 0x0f))};

    uint8_t rubicson_crc = tw_crc8(msg_rubicson_crc, 5, 0x31, 0x6c);

    return rubicson_crc == 0;
}

static void tw_solight_te44_extract_data(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)((g->data >> 28) & 0xff);
    g->battery_low = (uint8_t)(!((g->data >> 27) & 0x01));
    g->channel = (uint8_t)(((g->data >> 24) & 0x03) + 1);

    int16_t temp = (int16_t)((g->data >> 12) & 0x0fff);
    /* Handle signed data */
    if(temp & 0x0800) {
        temp |= 0xf000;
    }
    g->temp = (float)(temp / 10.0f);

    g->btn = WS_NO_BTN;
    g->humidity = WS_NO_HUMIDITY;
}

static void tw_solight_te44_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((!level) && duration >= c_solight_te44.te_long) {
            s->d.parser_step = 1; /* SaveDuration */
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;
        }
        break;

    case 1: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 2; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 2: /* CheckDuration */
        if(!level) {
            if(DURATION_DIFF(duration, c_solight_te44.te_short) < c_solight_te44.te_delta) {
                if(s->d.decode_count_bit == c_solight_te44.min_count_bit_for_found &&
                   tw_solight_te44_check(s)) {
                    s->g.data = s->d.decode_data;
                    s->g.data_count_bit = s->d.decode_count_bit;
                    tw_solight_te44_extract_data(s);
                    s->frame_ready = true;
                }
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;
                s->d.parser_step = 0;
            } else if(
                DURATION_DIFF(s->d.te_last, c_solight_te44.te_short) < c_solight_te44.te_delta) {
                if(DURATION_DIFF(duration, c_solight_te44.te_short * 2) <
                   c_solight_te44.te_delta) {
                    tw_add_bit(&s->d, 0);
                    s->d.parser_step = 1;
                } else if(
                    DURATION_DIFF(duration, c_solight_te44.te_short * 4) <
                    c_solight_te44.te_delta) {
                    tw_add_bit(&s->d, 1);
                    s->d.parser_step = 1;
                } else {
                    s->d.parser_step = 0;
                }
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 16. Auriol TH (HG0601A)                                              */
/* ------------------------------------------------------------------ */

#define AURIOL_TH_CONST_DATA 0b1110

static void tw_auriol_th_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_auriol_th_check(const tw_dec_t* s) {
    uint8_t type = (uint8_t)((s->d.decode_data >> 8) & 0x0F);

    if((type == AURIOL_TH_CONST_DATA) && ((s->d.decode_data >> 4) != 0xffffffff)) {
        return true;
    }
    return false;
}

static void tw_auriol_th_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)((g->data >> 31) & 0xFF);
    g->battery_low = (uint8_t)((g->data >> 30) & 1);
    g->channel = (uint8_t)(((g->data >> 25) & 0x03) + 1);
    g->btn = WS_NO_BTN;
    if(!((g->data >> 23) & 1)) {
        g->temp = (float)((g->data >> 13) & 0x07FF) / 10.0f;
    } else {
        g->temp = (float)((~(g->data >> 13) & 0x07FF) + 1) / -10.0f;
    }

    g->humidity = (uint8_t)((g->data >> 1) & 0x7F);
}

static void tw_auriol_th_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((!level) &&
           (DURATION_DIFF(duration, c_auriol_th.te_short * 8) < c_auriol_th.te_delta)) {
            /* Found sync */
            s->d.parser_step = 1; /* SaveDuration */
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;
        }
        break;

    case 1: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 2; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 2: /* CheckDuration */
        if(!level) {
            if(DURATION_DIFF(duration, c_auriol_th.te_short * 8) < c_auriol_th.te_delta) {
                /* Found sync */
                s->d.parser_step = 0;
                if((s->d.decode_count_bit == c_auriol_th.min_count_bit_for_found) &&
                   tw_auriol_th_check(s)) {
                    s->g.data = s->d.decode_data;
                    s->g.data_count_bit = s->d.decode_count_bit;
                    tw_auriol_th_remote(s);
                    s->frame_ready = true;
                    s->d.parser_step = 2;
                }
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;

                break;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_auriol_th.te_short) < c_auriol_th.te_delta) &&
                (DURATION_DIFF(duration, c_auriol_th.te_short * 2) < c_auriol_th.te_delta)) {
                tw_add_bit(&s->d, 0);
                s->d.parser_step = 1;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_auriol_th.te_short) < c_auriol_th.te_delta) &&
                (DURATION_DIFF(duration, c_auriol_th.te_short * 4) < c_auriol_th.te_delta * 2)) {
                tw_add_bit(&s->d, 1);
                s->d.parser_step = 1;
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 17. Oregon V1                                                        */
/* ------------------------------------------------------------------ */

#define OREGON_V1_HEADER_OK 0xFF

static void tw_oregon_v1_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_oregon_v1_check(const tw_dec_t* s) {
    if(!s->d.decode_data) return false;
    uint64_t data = tw_reverse_key(s->d.decode_data, 32);
    uint16_t crc = (uint16_t)((data & 0xff) + ((data >> 8) & 0xff) + ((data >> 16) & 0xff));
    crc = (uint16_t)((crc & 0xff) + ((crc >> 8) & 0xff));
    return (crc == (uint8_t)((data >> 24) & 0xFF));
}

static void tw_oregon_v1_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    uint64_t data = tw_reverse_key(g->data, 32);

    g->id = (uint32_t)(data & 0xFF);
    g->channel = (uint8_t)(((data >> 6) & 0x03) + 1);

    float temp_raw =
        ((float)((data >> 8) & 0x0F) * 0.1f) + (float)((data >> 12) & 0x0F) +
        (float)((data >> 16) & 0x0F) * 10.0f;
    if(!((data >> 21) & 1)) {
        g->temp = temp_raw;
    } else {
        g->temp = -temp_raw;
    }

    g->battery_low = (uint8_t)(!((g->data >> 23) & 1ULL));

    g->btn = WS_NO_BTN;
    g->humidity = WS_NO_HUMIDITY;
}

static void tw_oregon_v1_feed(tw_dec_t* s, bool level, uint32_t duration) {
    tw_manchester_event_t event = TwManchesterEventReset;
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((level) && (DURATION_DIFF(duration, c_oregon_v1.te_short) < c_oregon_v1.te_delta)) {
            s->d.parser_step = 1; /* FoundPreamble */
            s->d.te_last = duration;
            s->header_count = 0;
        }
        break;
    case 1: /* FoundPreamble */
        if(level) {
            /* keep high levels, if they suit our durations */
            if((DURATION_DIFF(duration, c_oregon_v1.te_short) < c_oregon_v1.te_delta) ||
               (DURATION_DIFF(duration, c_oregon_v1.te_short * 4) < c_oregon_v1.te_delta)) {
                s->d.te_last = duration;
            } else {
                s->d.parser_step = 0;
            }
        } else if(
            /* checking low levels */
            (DURATION_DIFF(duration, c_oregon_v1.te_short) < c_oregon_v1.te_delta) &&
            (DURATION_DIFF(s->d.te_last, c_oregon_v1.te_short) < c_oregon_v1.te_delta)) {
            /* Found header */
            s->header_count++;
        } else if(
            (DURATION_DIFF(duration, c_oregon_v1.te_short * 3) < c_oregon_v1.te_delta) &&
            (DURATION_DIFF(s->d.te_last, c_oregon_v1.te_short) < c_oregon_v1.te_delta)) {
            /* check header */
            if(s->header_count > 7u) {
                s->header_count = OREGON_V1_HEADER_OK;
            }
        } else if(
            (s->header_count == OREGON_V1_HEADER_OK) &&
            (DURATION_DIFF(s->d.te_last, c_oregon_v1.te_short * 4) < c_oregon_v1.te_delta)) {
            /* found all the necessary patterns */
            s->d.decode_data = 0;
            s->d.decode_count_bit = 1;
            tw_manchester_advance(
                s->manchester_state, TwManchesterEventReset, &s->manchester_state, NULL);
            s->d.parser_step = 2; /* Parse */
            if(duration < c_oregon_v1.te_short * 4u) {
                s->first_bit = 1;
            } else {
                s->first_bit = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    case 2: /* Parse */
        if(level) {
            if(DURATION_DIFF(duration, c_oregon_v1.te_short) < c_oregon_v1.te_delta) {
                event = TwManchesterEventShortHigh;
            } else if(DURATION_DIFF(duration, c_oregon_v1.te_long) < c_oregon_v1.te_delta) {
                event = TwManchesterEventLongHigh;
            } else {
                s->d.parser_step = 0;
            }
        } else {
            if(DURATION_DIFF(duration, c_oregon_v1.te_short) < c_oregon_v1.te_delta) {
                event = TwManchesterEventShortLow;
            } else if(DURATION_DIFF(duration, c_oregon_v1.te_long) < c_oregon_v1.te_delta) {
                event = TwManchesterEventLongLow;
            } else if(duration >= ((uint32_t)c_oregon_v1.te_long * 2u)) {
                if(s->d.decode_count_bit == c_oregon_v1.min_count_bit_for_found) {
                    if(s->first_bit) {
                        s->d.decode_data = ~s->d.decode_data | ((uint64_t)1 << 31);
                    }
                    if(tw_oregon_v1_check(s)) {
                        s->g.data = s->d.decode_data;
                        s->g.data_count_bit = s->d.decode_count_bit;
                        tw_oregon_v1_remote(s);
                        s->frame_ready = true;
                    }
                }
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;
                tw_manchester_advance(
                    s->manchester_state, TwManchesterEventReset, &s->manchester_state, NULL);
            } else {
                s->d.parser_step = 0;
            }
        }
        if(event != TwManchesterEventReset) {
            bool data = false;
            bool data_ok = tw_manchester_advance(
                s->manchester_state, event, &s->manchester_state, &data);

            if(data_ok) {
                s->d.decode_data = (s->d.decode_data << 1) | (uint8_t)(!data);
                s->d.decode_count_bit++;
            }
        }

        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 18. TX 8300                                                          */
/* ------------------------------------------------------------------ */

#define TX_8300_PACKAGE_SIZE 32

static void tw_tx_8300_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_tx_8300_check_crc(const tw_dec_t* s) {
    if(!s->package_2) return false;
    if(s->package_1 != (~s->package_2 & 0xFFFFFFFFu)) return false;

    uint16_t x = 0;
    uint16_t y = 0;
    for(int i = 0; i < 32; i += 4) {
        x = (uint16_t)(x + ((s->package_1 >> i) & 0x0F));
        y = (uint16_t)(y + ((s->package_1 >> i) & 0x05));
    }
    uint8_t crc = (uint8_t)((((~x) & 0xF) << 4) | ((~y) & 0xF));
    return (crc == (uint8_t)(s->d.decode_data & 0xFF));
}

static void tw_tx_8300_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->humidity =
        (uint8_t)((((g->data >> 28) & 0x0F) * 10) + ((g->data >> 24) & 0x0F));
    g->btn = WS_NO_BTN;
    if(!((g->data >> 22) & 0x03)) {
        g->battery_low = 0;
    } else {
        g->battery_low = 1;
    }
    g->channel = (uint8_t)((g->data >> 20) & 0x03);
    g->id = (uint32_t)((g->data >> 12) & 0x7F);

    float temp_raw = ((float)((g->data >> 8) & 0x0F) * 10.0f) + (float)((g->data >> 4) & 0x0F) +
                     (float)(g->data & 0x0F) * 0.1f;
    if(!((g->data >> 19) & 1)) {
        g->temp = temp_raw;
    } else {
        g->temp = -temp_raw;
    }
}

static void tw_tx_8300_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((level) && (DURATION_DIFF(duration, c_tx_8300.te_short * 2) < c_tx_8300.te_delta)) {
            s->d.parser_step = 1; /* CheckPreambule */
        }
        break;

    case 1: /* CheckPreambule */
        if((!level) && ((DURATION_DIFF(duration, c_tx_8300.te_short * 2) < c_tx_8300.te_delta) ||
                        (DURATION_DIFF(duration, c_tx_8300.te_short * 3) < c_tx_8300.te_delta))) {
            s->d.parser_step = 2; /* SaveDuration */
            s->d.decode_data = 0;
            s->d.decode_count_bit = 1;
            s->package_1 = 0;
            s->package_2 = 0;
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 2: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 3; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 3: /* CheckDuration */
        if(!level) {
            if(duration >= ((uint32_t)c_tx_8300.te_short * 5u)) {
                /* Found syncPostfix */
                if((s->d.decode_count_bit == c_tx_8300.min_count_bit_for_found) &&
                   tw_tx_8300_check_crc(s)) {
                    s->g.data = s->package_1;
                    s->g.data_count_bit = s->d.decode_count_bit;
                    tw_tx_8300_remote(s);
                    s->frame_ready = true;
                }
                s->d.decode_data = 0;
                s->d.decode_count_bit = 1;
                s->d.parser_step = 0;
                break;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_tx_8300.te_short) < c_tx_8300.te_delta) &&
                (DURATION_DIFF(duration, c_tx_8300.te_long) < c_tx_8300.te_delta * 2)) {
                tw_add_bit(&s->d, 1);
                s->d.parser_step = 2;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_tx_8300.te_short) < c_tx_8300.te_delta) &&
                (DURATION_DIFF(duration, c_tx_8300.te_short) < c_tx_8300.te_delta)) {
                tw_add_bit(&s->d, 0);
                s->d.parser_step = 2;
            } else {
                s->d.parser_step = 0;
            }

            if(s->d.decode_count_bit == TX_8300_PACKAGE_SIZE) {
                s->package_1 = (uint32_t)s->d.decode_data;
                s->d.decode_data = 0;
            } else if(s->d.decode_count_bit == TX_8300_PACKAGE_SIZE * 2) {
                s->package_2 = (uint32_t)s->d.decode_data;
                s->d.decode_data = 0;
            }

        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 19. Wendox W6726                                                     */
/* ------------------------------------------------------------------ */

static void tw_wendox_w6726_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_wendox_w6726_check(const tw_dec_t* s) {
    if(!s->d.decode_data) return false;
    uint8_t msg[] = {
        (uint8_t)(s->d.decode_data >> 28),
        (uint8_t)(s->d.decode_data >> 20),
        (uint8_t)(s->d.decode_data >> 12),
        (uint8_t)(s->d.decode_data >> 4)};

    uint8_t crc = tw_crc4(msg, 4, 0x9, 0xD);
    return (crc == (uint8_t)(s->d.decode_data & 0x0F));
}

static void tw_wendox_w6726_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)((g->data >> 24) & 0xFF);
    g->battery_low = (uint8_t)((g->data >> 6) & 1);
    g->channel = WS_NO_CHANNEL;

    if(((g->data >> 23) & 1)) {
        g->temp = (float)(((g->data >> 14) & 0x1FF) + 12) / 10.0f;
    } else {
        g->temp = (float)((~(g->data >> 14) & 0x1FF) + 1 - 12) / -10.0f;
    }

    if(g->temp < -50.0f) {
        g->temp = -50.0f;
    } else if(g->temp > 70.0f) {
        g->temp = 70.0f;
    }

    g->btn = WS_NO_BTN;
    g->humidity = WS_NO_HUMIDITY;
}

static void tw_wendox_w6726_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((level) && (DURATION_DIFF(duration, c_wendox_w6726.te_short) <
                       c_wendox_w6726.te_delta)) {
            s->d.parser_step = 1; /* CheckPreambule */
            s->d.te_last = duration;
            s->header_count = 0;
        }
        break;

    case 1: /* CheckPreambule */
        if(level) {
            s->d.te_last = duration;
        } else {
            if((DURATION_DIFF(s->d.te_last, c_wendox_w6726.te_short) <
                c_wendox_w6726.te_delta * 1) &&
               (DURATION_DIFF(duration, c_wendox_w6726.te_long) <
                c_wendox_w6726.te_delta * 2)) {
                s->header_count++;
            } else if((s->header_count > 4u) && (s->header_count < 12u)) {
                if((DURATION_DIFF(s->d.te_last, c_wendox_w6726.te_long) <
                    c_wendox_w6726.te_delta * 2) &&
                   (DURATION_DIFF(duration, c_wendox_w6726.te_short) <
                    c_wendox_w6726.te_delta)) {
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                    tw_add_bit(&s->d, 1);
                    s->d.parser_step = 2; /* SaveDuration */
                } else {
                    s->d.parser_step = 0;
                }

            } else {
                s->d.parser_step = 0;
            }
        }
        break;

    case 2: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 3; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 3: /* CheckDuration */
        if(!level) {
            if(duration >
               c_wendox_w6726.te_short + c_wendox_w6726.te_long) {
                if(DURATION_DIFF(s->d.te_last, c_wendox_w6726.te_short) <
                   c_wendox_w6726.te_delta) {
                    tw_add_bit(&s->d, 0);
                    s->d.parser_step = 2;
                } else if(
                    DURATION_DIFF(s->d.te_last, c_wendox_w6726.te_long) <
                    c_wendox_w6726.te_delta * 2) {
                    tw_add_bit(&s->d, 1);
                    s->d.parser_step = 2;
                } else {
                    s->d.parser_step = 0;
                }
                if((s->d.decode_count_bit == c_wendox_w6726.min_count_bit_for_found) &&
                   tw_wendox_w6726_check(s)) {
                    s->g.data = s->d.decode_data;
                    s->g.data_count_bit = s->d.decode_count_bit;
                    tw_wendox_w6726_remote(s);
                    s->frame_ready = true;
                }

                s->d.parser_step = 0;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_wendox_w6726.te_short) <
                 c_wendox_w6726.te_delta) &&
                (DURATION_DIFF(duration, c_wendox_w6726.te_long) <
                 c_wendox_w6726.te_delta * 3)) {
                tw_add_bit(&s->d, 0);
                s->d.parser_step = 2;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_wendox_w6726.te_long) <
                 c_wendox_w6726.te_delta * 2) &&
                (DURATION_DIFF(duration, c_wendox_w6726.te_short) < c_wendox_w6726.te_delta)) {
                tw_add_bit(&s->d, 1);
                s->d.parser_step = 2;
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 20. Auriol AHFL                                                      */
/* ------------------------------------------------------------------ */

#define AURIOL_AHFL_CONST_DATA 0b0100

static void tw_auriol_ahfl_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_auriol_ahfl_check(const tw_dec_t* s) {
    uint8_t type = (uint8_t)((s->d.decode_data >> 6) & 0x0F);

    if(type != AURIOL_AHFL_CONST_DATA) {
        /* Fail const data check */
        return false;
    }

    uint64_t payload = s->d.decode_data >> 6;
    /* Checksum is the last 6 bits of data */
    uint8_t checksum_received = (uint8_t)(s->d.decode_data & 0x3F);
    uint8_t checksum_calculated = 0;
    for(uint8_t i = 0; i < 9; i++) {
        checksum_calculated =
            (uint8_t)(checksum_calculated + ((payload >> (uint8_t)(i * 4)) & 0xF));
    }
    return checksum_received == checksum_calculated;
}

static void tw_auriol_ahfl_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)(g->data >> 34);
    g->battery_low = (uint8_t)((g->data >> 33) & 1);
    g->btn = (uint8_t)((g->data >> 32) & 1);
    g->channel = (uint8_t)(((g->data >> 30) & 0x3) + 1);
    if(!((g->data >> 29) & 1)) {
        g->temp = (float)((g->data >> 18) & 0x07FF) / 10.0f;
    } else {
        g->temp = (float)((~(g->data >> 18) & 0x07FF) + 1) / -10.0f;
    }
    g->humidity = (uint8_t)((g->data >> 11) & 0x7F);
}

static void tw_auriol_ahfl_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((!level) &&
           (DURATION_DIFF(duration, c_auriol_ahfl.te_short * 18) < c_auriol_ahfl.te_delta)) {
            /* Found syncPrefix */
            s->d.parser_step = 1; /* SaveDuration */
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;
        }
        break;
    case 1: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 2; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;
    case 2: /* CheckDuration */
        if(!level) {
            if(DURATION_DIFF(s->d.te_last, c_auriol_ahfl.te_short) < c_auriol_ahfl.te_delta) {
                if(DURATION_DIFF(duration, c_auriol_ahfl.te_short * 18) <
                   c_auriol_ahfl.te_delta * 8) {
                    /* Found syncPostfix */
                    s->d.parser_step = 0;
                    if((s->d.decode_count_bit == c_auriol_ahfl.min_count_bit_for_found) &&
                       tw_auriol_ahfl_check(s)) {
                        s->g.data = s->d.decode_data;
                        s->g.data_count_bit = s->d.decode_count_bit;
                        tw_auriol_ahfl_remote(s);
                        s->frame_ready = true;
                    } else if(s->d.decode_count_bit == 1u) {
                        s->d.parser_step = 1;
                    }
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                } else if(
                    DURATION_DIFF(duration, c_auriol_ahfl.te_long) <
                    c_auriol_ahfl.te_delta * 2) {
                    tw_add_bit(&s->d, 0);
                    s->d.parser_step = 1;
                } else if(
                    DURATION_DIFF(duration, c_auriol_ahfl.te_long * 2) <
                    c_auriol_ahfl.te_delta * 4) {
                    tw_add_bit(&s->d, 1);
                    s->d.parser_step = 1;
                } else {
                    s->d.parser_step = 0;
                }
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 21. Kedsum TH                                                        */
/* ------------------------------------------------------------------ */

static void tw_kedsum_th_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_kedsum_th_check_crc(const tw_dec_t* s) {
    uint8_t msg[] = {
        (uint8_t)(s->d.decode_data >> 32),
        (uint8_t)(s->d.decode_data >> 24),
        (uint8_t)(s->d.decode_data >> 16),
        (uint8_t)(s->d.decode_data >> 8),
        (uint8_t)s->d.decode_data};

    uint8_t crc = tw_crc4(msg, 4, 0x03, 0); /* CRC-4 poly 0x3 init 0x0 xor last 4 bits */
    crc ^= (uint8_t)(msg[4] >> 4);          /* last nibble is only XORed */
    return (crc == (uint8_t)(msg[4] & 0x0F));
}

static void tw_kedsum_th_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)(g->data >> 32);
    if((g->data >> 30) & 0x3) {
        g->battery_low = 0;
    } else {
        g->battery_low = 1;
    }
    g->channel = (uint8_t)(((g->data >> 28) & 0x3) + 1);
    g->btn = WS_NO_BTN;
    uint16_t temp_raw = (uint16_t)((((g->data >> 16) & 0x0f) << 8) |
                                   (((g->data >> 20) & 0x0f) << 4) | ((g->data >> 24) & 0x0f));
    g->temp = TW_F_TO_C(((float)temp_raw - 900.0f) / 10.0f);
    g->humidity =
        (uint8_t)((((g->data >> 8) & 0x0f) << 4) | ((g->data >> 12) & 0x0f));
}

static void tw_kedsum_th_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((level) && (DURATION_DIFF(duration, c_kedsum_th.te_short) < c_kedsum_th.te_delta)) {
            s->d.parser_step = 1; /* CheckPreambule */
            s->d.te_last = duration;
            s->header_count = 0;
        }
        break;

    case 1: /* CheckPreambule */
        if(level) {
            s->d.te_last = duration;
        } else {
            if((DURATION_DIFF(s->d.te_last, c_kedsum_th.te_short) < c_kedsum_th.te_delta) &&
               (DURATION_DIFF(duration, c_kedsum_th.te_long * 4) < c_kedsum_th.te_delta * 4)) {
                /* Found preambule */
                s->header_count++;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_kedsum_th.te_short) < c_kedsum_th.te_delta) &&
                (duration < (c_kedsum_th.te_long * 2 + c_kedsum_th.te_delta * 2))) {
                /* Found syncPrefix */
                if(s->header_count > 0u) {
                    s->d.parser_step = 2; /* SaveDuration */
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                    if((DURATION_DIFF(s->d.te_last, c_kedsum_th.te_short) <
                        c_kedsum_th.te_delta) &&
                       (DURATION_DIFF(duration, c_kedsum_th.te_long) <
                        c_kedsum_th.te_delta * 2)) {
                        tw_add_bit(&s->d, 0);
                        s->d.parser_step = 2;
                    } else if(
                        (DURATION_DIFF(s->d.te_last, c_kedsum_th.te_short) <
                         c_kedsum_th.te_delta) &&
                        (DURATION_DIFF(duration, c_kedsum_th.te_long * 2) <
                         c_kedsum_th.te_delta * 4)) {
                        tw_add_bit(&s->d, 1);
                        s->d.parser_step = 2;
                    } else {
                        s->d.parser_step = 0;
                    }
                }
            } else {
                s->d.parser_step = 0;
            }
        }
        break;

    case 2: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 3; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 3: /* CheckDuration */
        if(!level) {
            if(DURATION_DIFF(duration, c_kedsum_th.te_long * 4) < c_kedsum_th.te_delta * 4) {
                /* Found syncPostfix */
                if((s->d.decode_count_bit == c_kedsum_th.min_count_bit_for_found) &&
                   tw_kedsum_th_check_crc(s)) {
                    s->g.data = s->d.decode_data;
                    s->g.data_count_bit = s->d.decode_count_bit;
                    tw_kedsum_th_remote(s);
                    s->frame_ready = true;
                }
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;
                s->d.parser_step = 0;
                break;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_kedsum_th.te_short) < c_kedsum_th.te_delta) &&
                (DURATION_DIFF(duration, c_kedsum_th.te_long) < c_kedsum_th.te_delta * 2)) {
                tw_add_bit(&s->d, 0);
                s->d.parser_step = 2;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_kedsum_th.te_short) < c_kedsum_th.te_delta) &&
                (DURATION_DIFF(duration, c_kedsum_th.te_long * 2) < c_kedsum_th.te_delta * 4)) {
                tw_add_bit(&s->d, 1);
                s->d.parser_step = 2;
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 22. EMOS E601x                                                       */
/* ------------------------------------------------------------------ */

#define E601X_MAGIC_HEADER 0xaaa583ull

static void tw_emose601x_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_emose601x_check(const tw_dec_t* s) {
    uint8_t msg[] = {
        (uint8_t)(s->upper_decode_data >> 48),
        (uint8_t)(s->upper_decode_data >> 40),
        (uint8_t)(s->upper_decode_data >> 32),
        (uint8_t)(s->upper_decode_data >> 24),
        (uint8_t)(s->upper_decode_data >> 16),
        (uint8_t)(s->upper_decode_data >> 8),
        (uint8_t)s->upper_decode_data,
        (uint8_t)(s->d.decode_data >> 56),
        (uint8_t)(s->d.decode_data >> 48),
        (uint8_t)(s->d.decode_data >> 40),
        (uint8_t)(s->d.decode_data >> 32),
        (uint8_t)(s->d.decode_data >> 24),
        (uint8_t)(s->d.decode_data >> 16)};

    uint8_t sum = tw_add_bytes(msg, 13);
    return (sum == (uint8_t)((s->d.decode_data >> 8) & 0xff));
}

static void tw_emose601x_extract_data(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)((s->upper_decode_data >> 24) & 0xff);
    g->battery_low = (uint8_t)((s->d.decode_data >> 10) & 1);
    g->btn = WS_NO_BTN;
    int16_t temp = (int16_t)((s->d.decode_data >> 40) & 0xfff);
    /* Handle signed data */
    if(temp & 0x800) {
        temp |= 0xf000;
    }
    g->temp = (float)temp / 10.0f;
    g->humidity = (uint8_t)((s->d.decode_data >> 32) & 0xff);
    g->channel = (uint8_t)((s->d.decode_data >> 52) & 0x03);
    g->data = (s->d.decode_data >> 16);
}

static void tw_emose601x_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((level) &&
           (DURATION_DIFF(duration, c_emose601x.te_short * 7) < c_emose601x.te_delta * 2)) {
            s->d.parser_step = 1; /* CheckPreamble */
            s->d.te_last = duration;
        }
        break;

    case 1: /* CheckPreamble */
        if(level) {
            s->d.te_last = duration;
        } else {
            if((DURATION_DIFF(s->d.te_last, c_emose601x.te_short * 7) <
                c_emose601x.te_delta * 2) &&
               (DURATION_DIFF(duration, c_emose601x.te_short) < c_emose601x.te_delta)) {
                /* Found preamble */
                s->d.parser_step = 2; /* SaveDuration */
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;
            } else {
                s->d.parser_step = 0;
            }
        }
        break;

    case 2: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 3; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 3: /* CheckDuration */
        if(!level) {
            if((DURATION_DIFF(s->d.te_last, c_emose601x.te_short) < c_emose601x.te_delta) &&
               (DURATION_DIFF(duration, c_emose601x.te_long) < c_emose601x.te_delta)) {
                tw_add_to_128_bit(&s->d, 0, &s->upper_decode_data);
                s->d.parser_step = 2;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_emose601x.te_long) < c_emose601x.te_delta) &&
                (DURATION_DIFF(duration, c_emose601x.te_short) < c_emose601x.te_delta)) {
                tw_add_to_128_bit(&s->d, 1, &s->upper_decode_data);
                s->d.parser_step = 2;
            } else {
                s->d.parser_step = 0;
                break;
            }

            /* Bail out if the header doesn't match */
            if(s->d.decode_count_bit == c_emose601x.min_count_bit_for_found) {
                if(s->d.decode_data != E601X_MAGIC_HEADER) {
                    s->d.parser_step = 0;
                    break;
                }
            }

            if(s->d.decode_count_bit == 120u) {
                s->g.data_count_bit = s->d.decode_count_bit;
                if(tw_emose601x_check(s)) {
                    tw_emose601x_extract_data(s);
                    s->frame_ready = true;
                }
                break;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 23. Acurite 5n1                                                      */
/* ------------------------------------------------------------------ */

static void tw_acurite_5n1_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_acurite_5n1_check_crc(const tw_dec_t* s) {
    uint8_t msg[] = {
        (uint8_t)(s->d.decode_data >> 56),
        (uint8_t)(s->d.decode_data >> 48),
        (uint8_t)(s->d.decode_data >> 40),
        (uint8_t)(s->d.decode_data >> 32),
        (uint8_t)(s->d.decode_data >> 24),
        (uint8_t)(s->d.decode_data >> 16),
        (uint8_t)(s->d.decode_data >> 8)};

    if((tw_add_bytes(msg, 7) == (uint8_t)(s->d.decode_data & 0xFF)) &&
       (!tw_parity_bytes(&msg[2], 5))) {
        return true;
    }
    return false;
}

static bool tw_acurite_5n1_check_message_type(const tw_dec_t* s) {
    if(((s->d.decode_data >> 40) & 0x3F) == 0x38) {
        return true;
    }
    return false;
}

static void tw_acurite_5n1_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    static const uint8_t channel[] = {3, 0, 2, 1};
    uint8_t channel_raw = (uint8_t)((g->data >> 62) & 0x03);
    g->channel = channel[channel_raw];
    g->id = (uint32_t)((g->data >> 48) & 0x3FFF);
    g->battery_low = (uint8_t)(!((g->data >> 46) & 1));
    g->humidity = (uint8_t)((g->data >> 8) & 0x7F);

    uint16_t temp_raw =
        (uint16_t)(((g->data >> (24 - 7)) & 0x780) | ((g->data >> 16) & 0x7F));
    g->temp = TW_F_TO_C(((float)temp_raw - 400.0f) / 10.0f);

    g->btn = WS_NO_BTN;
}

static void tw_acurite_5n1_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((level) &&
           (DURATION_DIFF(duration, c_acurite_5n1.te_short * 3) < c_acurite_5n1.te_delta * 2)) {
            s->d.parser_step = 1; /* CheckPreambule */
            s->d.te_last = duration;
            s->header_count = 0;
        }
        break;

    case 1: /* CheckPreambule */
        if(level) {
            s->d.te_last = duration;
        } else {
            if((DURATION_DIFF(s->d.te_last, c_acurite_5n1.te_short * 3) <
                c_acurite_5n1.te_delta * 2) &&
               (DURATION_DIFF(duration, c_acurite_5n1.te_short * 3) <
                c_acurite_5n1.te_delta * 2)) {
                /* Found preambule */
                s->header_count++;
            } else if((s->header_count > 2u) && (s->header_count < 5u)) {
                if((DURATION_DIFF(s->d.te_last, c_acurite_5n1.te_short) <
                    c_acurite_5n1.te_delta) &&
                   (DURATION_DIFF(duration, c_acurite_5n1.te_long) < c_acurite_5n1.te_delta)) {
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                    tw_add_bit(&s->d, 0);
                    s->d.parser_step = 2; /* SaveDuration */
                } else if(
                    (DURATION_DIFF(s->d.te_last, c_acurite_5n1.te_long) < c_acurite_5n1.te_delta) &&
                    (DURATION_DIFF(duration, c_acurite_5n1.te_short) < c_acurite_5n1.te_delta)) {
                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                    tw_add_bit(&s->d, 1);
                    s->d.parser_step = 2;
                } else {
                    s->d.parser_step = 0;
                }
            } else {
                s->d.parser_step = 0;
            }
        }
        break;

    case 2: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 3; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 3: /* CheckDuration */
        if(!level) {
            if(duration >= ((uint32_t)c_acurite_5n1.te_short * 5u)) {
                if((s->d.decode_count_bit == c_acurite_5n1.min_count_bit_for_found) &&
                   tw_acurite_5n1_check_crc(s) && tw_acurite_5n1_check_message_type(s)) {
                    s->g.data = s->d.decode_data;
                    s->g.data_count_bit = s->d.decode_count_bit;
                    tw_acurite_5n1_remote(s);
                    s->frame_ready = true;
                }
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;
                s->d.parser_step = 0;
                break;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_acurite_5n1.te_short) < c_acurite_5n1.te_delta) &&
                (DURATION_DIFF(duration, c_acurite_5n1.te_long) < c_acurite_5n1.te_delta)) {
                tw_add_bit(&s->d, 0);
                s->d.parser_step = 2;
            } else if(
                (DURATION_DIFF(s->d.te_last, c_acurite_5n1.te_long) < c_acurite_5n1.te_delta) &&
                (DURATION_DIFF(duration, c_acurite_5n1.te_short) < c_acurite_5n1.te_delta)) {
                tw_add_bit(&s->d, 1);
                s->d.parser_step = 2;
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 24. Bresser 3CH                                                      */
/* ------------------------------------------------------------------ */

static void tw_bresser_3ch_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_bresser_3ch_check(const tw_dec_t* s) {
    if(!s->d.decode_data) return false;

    uint8_t sum = (uint8_t)((uint8_t)(s->d.decode_data >> 32) + (uint8_t)(s->d.decode_data >> 24) +
                            (uint8_t)(s->d.decode_data >> 16) + (uint8_t)(s->d.decode_data >> 8)) &
                  0xff;

    return (uint8_t)(s->d.decode_data & 0xff) == sum;
}

static void tw_bresser_3ch_extract_data(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)((g->data >> 32) & 0xff);
    g->battery_low = (uint8_t)((g->data >> 31) & 0x1);
    g->btn = (uint8_t)((g->data >> 30) & 0x1);
    g->channel = (uint8_t)((g->data >> 28) & 0x3);

    int16_t temp = (int16_t)((g->data >> 16) & 0xfff);
    g->temp = TW_F_TO_C((float)(temp - 900) / 10.0f);

    g->humidity = (uint8_t)((g->data >> 8) & 0xff);
}

static void tw_bresser_3ch_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if(level && DURATION_DIFF(duration, c_bresser_3ch.te_short * 3) <
                        c_bresser_3ch.te_delta) {
            s->d.te_last = duration;
            s->d.parser_step = 1; /* PreambleDn */
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;
        }
        break;

    case 1: /* PreambleDn */
        if((!level) && DURATION_DIFF(duration, c_bresser_3ch.te_short * 3) <
                           c_bresser_3ch.te_delta) {
            if(DURATION_DIFF(s->d.te_last, c_bresser_3ch.te_short * 12) <
               c_bresser_3ch.te_delta * 2) {
                /* End of sync after 4*750 (12*250) high values, start reading the message */
                s->d.parser_step = 3; /* SaveDuration */
            } else {
                s->d.parser_step = 2; /* PreambleUp */
            }
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 2: /* PreambleUp */
        if(level && DURATION_DIFF(duration, c_bresser_3ch.te_short * 3) <
                        c_bresser_3ch.te_delta) {
            s->d.te_last = s->d.te_last + duration;
            s->d.parser_step = 1; /* PreambleDn */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 3: /* SaveDuration */
        if(s->d.decode_count_bit == c_bresser_3ch.min_count_bit_for_found) {
            if(tw_bresser_3ch_check(s)) {
                s->g.data = s->d.decode_data;
                s->g.data_count_bit = s->d.decode_count_bit;
                tw_bresser_3ch_extract_data(s);
                s->frame_ready = true;
            }
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;
            s->d.parser_step = 0;
        } else if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 4; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 4: /* CheckDuration */
        if(!level) {
            if(DURATION_DIFF(s->d.te_last, c_bresser_3ch.te_short) < c_bresser_3ch.te_delta &&
               DURATION_DIFF(duration, c_bresser_3ch.te_long) < c_bresser_3ch.te_delta) {
                tw_add_bit(&s->d, 0);
                s->d.parser_step = 3;
            } else if(
                DURATION_DIFF(s->d.te_last, c_bresser_3ch.te_long) < c_bresser_3ch.te_delta &&
                DURATION_DIFF(duration, c_bresser_3ch.te_short) < c_bresser_3ch.te_delta) {
                tw_add_bit(&s->d, 1);
                s->d.parser_step = 3;
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 25. Vauno EN8822C                                                    */
/* ------------------------------------------------------------------ */

static void tw_vauno_en8822c_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
}

static bool tw_vauno_en8822c_check(const tw_dec_t* s) {
    if(!s->d.decode_data) return false;

    /* The sum of all nibbles should match the last 6 bits */
    uint8_t sum = 0;
    for(uint8_t i = 6; i <= 38; i += 4) {
        sum = (uint8_t)(sum + ((s->d.decode_data >> i) & 0x0f));
    }

    return sum != 0 && (sum & 0x3f) == (uint8_t)(s->d.decode_data & 0x3f);
}

static void tw_vauno_en8822c_extract_data(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    g->id = (uint32_t)((g->data >> 34) & 0xff);
    g->battery_low = (uint8_t)((g->data >> 33) & 0x01);
    g->channel = (uint8_t)((g->data >> 30) & 0x03);

    int16_t temp = (int16_t)((g->data >> 18) & 0x0fff);
    /* Handle signed data */
    if(temp & 0x0800) {
        temp |= 0xf000;
    }
    g->temp = (float)temp / 10.0f;

    g->humidity = (uint8_t)((g->data >> 11) & 0x7f);
    g->btn = WS_NO_BTN;
}

static void tw_vauno_en8822c_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if((!level) && DURATION_DIFF(duration, c_vauno_en8822c.te_long * 4) <
                           c_vauno_en8822c.te_delta) {
            s->d.parser_step = 1; /* SaveDuration */
            s->d.decode_data = 0;
            s->d.decode_count_bit = 0;
        }
        break;

    case 1: /* SaveDuration */
        if(level) {
            s->d.te_last = duration;
            s->d.parser_step = 2; /* CheckDuration */
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 2: /* CheckDuration */
        if(!level) {
            if(DURATION_DIFF(s->d.te_last, c_vauno_en8822c.te_short) <
               c_vauno_en8822c.te_delta) {
                if(DURATION_DIFF(duration, c_vauno_en8822c.te_long * 2) <
                   c_vauno_en8822c.te_delta) {
                    tw_add_bit(&s->d, 1);
                    s->d.parser_step = 1;
                } else if(
                    DURATION_DIFF(duration, c_vauno_en8822c.te_long) <
                    c_vauno_en8822c.te_delta) {
                    tw_add_bit(&s->d, 0);
                    s->d.parser_step = 1;
                } else if(
                    DURATION_DIFF(duration, c_vauno_en8822c.te_long * 4) <
                    c_vauno_en8822c.te_delta) {
                    s->d.parser_step = 0;
                    if(s->d.decode_count_bit == c_vauno_en8822c.min_count_bit_for_found &&
                       tw_vauno_en8822c_check(s)) {
                        s->g.data = s->d.decode_data;
                        s->g.data_count_bit = s->d.decode_count_bit;
                        tw_vauno_en8822c_extract_data(s);
                        s->frame_ready = true;
                    } else if(s->d.decode_count_bit == 1u) {
                        s->d.parser_step = 1;
                    }

                    s->d.decode_data = 0;
                    s->d.decode_count_bit = 0;
                } else {
                    s->d.parser_step = 0;
                }
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 26. BL999                                                            */
/* ------------------------------------------------------------------ */

static void tw_bl999_reset(tw_dec_t* s) {
    s->d.parser_step = 0;
    s->d.decode_data = 0;
    s->d.decode_count_bit = 0;
    s->d.te_last = 0;
}

/* Decoding raw data; returns false when checksum or range check fails */
static bool tw_bl999_remote(tw_dec_t* s) {
    tw_generic_t* g = &s->g;
    uint64_t raw36 = g->data & 0xFFFFFFFFFull; /* 36 bit */

    uint8_t nib[9];
    for(int i = 0; i < 9; i++) {
        uint8_t n = (uint8_t)((raw36 >> ((8 - i) * 4)) & 0xF);

        /* nibble reverse */
        n = (uint8_t)(((n & 0xC) >> 2) | ((n & 0x3) << 2));
        n = (uint8_t)(((n & 0xA) >> 1) | ((n & 0x5) << 1));

        nib[i] = n;
    }

    g->id = (uint32_t)(((uint32_t)nib[0] << 4) | nib[1]);
    g->channel = (uint8_t)(((nib[1] & 1) << 1) | ((nib[1] & 2) >> 1));
    g->battery_low = (uint8_t)(nib[2] & 0x1);

    /* temp */
    int16_t temp_raw = (int16_t)(((uint16_t)nib[5] << 8) | ((uint16_t)nib[4] << 4) | nib[3]);
    if(temp_raw & 0x800) {
        temp_raw |= 0xF000;
    }
    g->temp = (float)temp_raw / 10.0f;

    /* humidity */
    uint8_t hum_raw_u8 = (uint8_t)(((uint16_t)nib[7] << 4) | nib[6]);
    int8_t hum_tc = (int8_t)hum_raw_u8;
    int hum_val = 100;
    if(hum_tc < 0) {
        hum_val -= -hum_tc;
    } else {
        hum_val -= hum_tc;
    }
    g->humidity = (uint8_t)hum_val;

    /* checksum: sum first 8 nibbles, keep the low nibble */
    int sum = 0;
    for(uint8_t i = 0; i < 9 - 1; i++) {
        sum += nib[i];
    }
    sum &= 15;

    /* limit temperature to valid range for this type of sensor */
    if(g->temp < -40.0f || g->temp > 50.0f) {
        return false;
    }

    /* returns true if calculated check sum matches received */
    return sum == nib[9 - 1];
}

static void tw_bl999_feed(tw_dec_t* s, bool level, uint32_t duration) {
    switch(s->d.parser_step) {
    case 0: /* Reset */
        if(!level) {
            if(DURATION_DIFF(duration, 9000) < 1300) {
                s->d.parser_step = 1; /* GotStart */
                s->d.decode_data = 0;
                s->d.decode_count_bit = 0;
            }
        }
        break;

    case 1: /* GotStart */
        if(level) {
            if(DURATION_DIFF(duration, c_bl999.te_short) < c_bl999.te_delta) {
                s->d.parser_step = 2; /* GotHigh */
            } else {
                s->d.parser_step = 0;
            }
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 2: /* GotHigh */
        if(!level) {
            s->d.parser_step = 3; /* CheckBit */
            s->d.te_last = duration;
        } else {
            s->d.parser_step = 0;
        }
        break;

    case 3: /* CheckBit */ {
        uint32_t low_dur = s->d.te_last;
        if(DURATION_DIFF(low_dur, 1850) < 600) {
            tw_add_bit(&s->d, 0);
        } else if(DURATION_DIFF(low_dur, 3900) < 700) {
            tw_add_bit(&s->d, 1);
        } else {
            if(DURATION_DIFF(low_dur, 9000) < 1300) {
                if(s->d.decode_count_bit == c_bl999.min_count_bit_for_found) {
                    s->g.data = s->d.decode_data;
                    s->g.data_count_bit = s->d.decode_count_bit;
                    if(!tw_bl999_remote(s)) {
                        s->d.parser_step = 0;
                        break;
                    }

                    s->frame_ready = true;
                }
            }
            s->d.parser_step = 0;
            break;
        }

        if(s->d.decode_count_bit >= c_bl999.min_count_bit_for_found) {
            s->g.data = s->d.decode_data;
            s->g.data_count_bit = s->d.decode_count_bit;
            if(!tw_bl999_remote(s)) {
                s->d.parser_step = 0;
                break;
            }

            s->frame_ready = true;
            s->d.parser_step = 0;
        } else {
            if(level && (DURATION_DIFF(duration, c_bl999.te_short) < c_bl999.te_delta)) {
                s->d.parser_step = 2; /* GotHigh */
            } else {
                s->d.parser_step = 0;
            }
        }
    } break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Registry                                                             */
/* ------------------------------------------------------------------ */

typedef void (*tw_feed_fn_t)(tw_dec_t*, bool, uint32_t);
typedef void (*tw_init_fn_t)(tw_dec_t*);

typedef struct {
    const char* name;
    tw_feed_fn_t feed;
    tw_init_fn_t init; /* NULL when plain zero-init + Manchester reset suffices */
} tw_protocol_t;

static const tw_protocol_t k_protocols[] = {
    {"inFactory-TH", tw_infactory_feed, tw_infactory_reset},
    {"ThermoPRO-TX4", tw_thermopro_tx4_feed, tw_thermopro_tx4_reset},
    {"Nexus-TH", tw_nexus_th_feed, tw_nexus_th_reset},
    {"GT-WT02", tw_gt_wt_02_feed, tw_gt_wt_02_reset},
    {"GT-WT03", tw_gt_wt_03_feed, tw_gt_wt_03_reset},
    {"Acurite-606TX", tw_acurite_606tx_feed, tw_acurite_606tx_reset},
    {"Acurite-609TXC", tw_acurite_609txc_feed, tw_acurite_609txc_reset},
    {"Acurite-986", tw_acurite_986_feed, tw_acurite_986_reset},
    {"LaCrosse_TX", tw_lacrosse_tx_feed, tw_lacrosse_tx_reset},
    {"TX141THBv2", tw_lacrosse_tx141thbv2_feed, tw_lacrosse_tx141thbv2_reset},
    {"Oregon2", tw_oregon2_feed, tw_oregon2_init},
    {"Oregon3", tw_oregon3_feed, tw_oregon3_init},
    {"Acurite 592TXR", tw_acurite_592txr_feed, tw_acurite_592txr_reset},
    {"Ambient_Weather", tw_ambient_weather_feed, tw_ambient_weather_init},
    {"Solight TE44", tw_solight_te44_feed, tw_solight_te44_reset},
    {"Auriol HG06061", tw_auriol_th_feed, tw_auriol_th_reset},
    {"Oregon-v1", tw_oregon_v1_feed, tw_oregon_v1_reset},
    {"TX8300", tw_tx_8300_feed, tw_tx_8300_reset},
    {"Wendox W6726", tw_wendox_w6726_feed, tw_wendox_w6726_reset},
    {"Auriol AHFL", tw_auriol_ahfl_feed, tw_auriol_ahfl_reset},
    {"Kedsum-TH", tw_kedsum_th_feed, tw_kedsum_th_reset},
    {"EMOS E601x", tw_emose601x_feed, tw_emose601x_reset},
    {"Acurite 5n1", tw_acurite_5n1_feed, tw_acurite_5n1_reset},
    {"Bresser-3CH", tw_bresser_3ch_feed, tw_bresser_3ch_reset},
    {"Vauno-EN8822C", tw_vauno_en8822c_feed, tw_vauno_en8822c_reset},
    {"BL999", tw_bl999_feed, tw_bl999_reset},
};

#define TW_PROTOCOL_COUNT (sizeof(k_protocols) / sizeof(k_protocols[0]))

/* ------------------------------------------------------------------ */
/* Public API                                                           */
/* ------------------------------------------------------------------ */

size_t triada_weather_protocol_count(void) {
    return TW_PROTOCOL_COUNT;
}

const char* triada_weather_protocol_name(size_t index) {
    if(index >= TW_PROTOCOL_COUNT) {
        return NULL;
    }
    return k_protocols[index].name;
}

static void tw_populate(triada_weather_reading_t* r, const tw_protocol_t* p, const tw_dec_t* s) {
    const tw_generic_t* g = &s->g;
    size_t i;
    memset(r, 0, sizeof(*r));
    for(i = 0; i < sizeof(r->protocol) - 1u && p->name[i] != '\0'; i++) {
        r->protocol[i] = p->name[i];
    }
    r->protocol[i] = '\0';

    r->data = g->data;
    r->bits = g->data_count_bit;
    r->id = g->id;
    r->has_id = (g->id != WS_NO_ID);
    r->channel = g->channel;
    r->has_channel = (g->channel != WS_NO_CHANNEL);
    r->battery_low = (g->battery_low != 0);
    r->has_battery_low = (g->battery_low != WS_NO_BATT);
    r->temp_c = g->temp;
    r->has_temp = (g->temp != WS_NO_TEMPERATURE);
    r->humidity_pct = g->humidity;
    r->has_humidity = (g->humidity != WS_NO_HUMIDITY);
    r->btn = g->btn;
    r->has_btn = (g->btn != WS_NO_BTN);
}

size_t triada_weather_decode(const uint16_t* durations_us, size_t count, uint8_t first_level,
                             triada_weather_cb_t cb, void* ctx) {
    tw_dec_t states[TW_PROTOCOL_COUNT];
    size_t reported = 0;
    size_t i;
    size_t p;

    memset(states, 0, sizeof(states));

    /* alloc-time initialisation matching the Flipper decoders; every decoder
     * starts with the Manchester reset state (Mid1) */
    for(p = 0; p < TW_PROTOCOL_COUNT; p++) {
        if(k_protocols[p].init != NULL) {
            k_protocols[p].init(&states[p]);
        } else {
            states[p].manchester_state = TwManchesterStateMid1;
        }
    }

    for(i = 0; i < count; i++) {
        bool level = ((first_level & 1u) != 0u);
        if((i & 1u) != 0u) {
            level = !level;
        }
        uint32_t duration = durations_us[i];

        for(p = 0; p < TW_PROTOCOL_COUNT; p++) {
            tw_dec_t* s = &states[p];
            k_protocols[p].feed(s, level, duration);
            if(s->frame_ready) {
                s->frame_ready = false;
                if(cb != NULL) {
                    triada_weather_reading_t reading;
                    tw_populate(&reading, &k_protocols[p], s);
                    cb(&reading, ctx);
                }
                reported++;
            }
        }
    }

    return reported;
}
