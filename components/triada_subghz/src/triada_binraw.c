/* triada_binraw.c - pure C11 port of Momentum's Bin RAW validator/decoder.
 *
 * Source reference (read-only): momentum-triada lib/subghz/protocols/bin_raw.c
 *   subghz_protocol_bin_raw_check_remote_controller(), the helpers
 *   subghz_protocol_bin_raw_get_full_byte()/set_bit_array()/add_bytes(), and
 *   the streaming decoder (feed + data_input_rssi state machine). */

#include "triada_binraw.h"

#include <string.h>

#define BR_BUF_RAW_SIZE TRIADA_BINRAW_RAW_SIZE
#define BR_BUF_DATA_SIZE TRIADA_BINRAW_DATA_SIZE
#define BR_SEARCH_CLASSES 20
#define BR_TE_MIN_COUNT 40
#define BR_MAX_MARKUP_COUNT TRIADA_BINRAW_MAX_MARKUP
#define BR_TE_LONG 65000u

typedef struct {
    float data;
    uint16_t count;
} br_class_t;

typedef struct {
    uint16_t byte_bias;
    uint16_t bit_count;
} br_markup_t;

static uint16_t br_get_full_byte(uint16_t bit_count) {
    if ((bit_count & 0x7u) != 0u) {
        return (uint16_t)((bit_count >> 3) + 1u);
    }
    return (uint16_t)(bit_count >> 3);
}

static void br_set_bit_array(bool bit_value, uint8_t data_array[], size_t set_index_bit) {
    if (set_index_bit >= (size_t)BR_BUF_DATA_SIZE * 8u) {
        return;
    }
    const size_t byte = set_index_bit >> 3;
    const uint8_t mask = (uint8_t)(1u << (7u - (set_index_bit & 0x7u)));
    if (bit_value) {
        data_array[byte] |= mask;
    } else {
        data_array[byte] &= (uint8_t)~mask;
    }
}

static int32_t br_abs32(int32_t v) {
    return (v < 0) ? -v : v;
}

/* roundf() replacement (half away from zero), no libm dependency. */
static int32_t br_roundf(float v) {
    return (int32_t)((v >= 0.0f) ? (v + 0.5f) : (v - 0.5f));
}

static float br_diff(float x, float y) {
    return (x < y) ? (y - x) : (x - y);
}

static float br_diff_i(int32_t x, int32_t y) {
    return (x < y) ? (float)(y - x) : (float)(x - y);
}

/* subghz_protocol_blocks_add_bytes(): sum of bytes, low 8 bits. */
static uint8_t br_add_bytes(const uint8_t* msg, size_t size) {
    uint32_t sum = 0;
    for (size_t i = 0; i < size; i++) {
        sum += msg[i];
    }
    return (uint8_t)sum;
}

/* Core classifier. data[] and markup[] are caller-provided scratch buffers
 * (zeroed here) so the streaming decoder can keep the decoded result. */
static bool br_check_impl(
    const int32_t* data_raw,
    size_t count,
    uint8_t* data,
    br_markup_t* markup,
    triada_binraw_detail_t* detail) {
    memset(data, 0, BR_BUF_DATA_SIZE);
    memset(markup, 0, BR_MAX_MARKUP_COUNT * sizeof(br_markup_t));
    if (detail != NULL) {
        memset(detail, 0, sizeof(*detail));
        detail->type = TRIADA_BINRAW_TYPE_UNKNOWN;
    }
    /* The reference expects at least 100 trailing samples to strip; shorter
     * captures are rejected safely instead of underflowing. */
    if (data_raw == NULL || count <= 100u) {
        return false;
    }
    const size_t n_raw = (count > BR_BUF_RAW_SIZE) ? (size_t)BR_BUF_RAW_SIZE : count;

    br_class_t classes[BR_SEARCH_CLASSES];
    memset(classes, 0, sizeof(classes));

    uint16_t data_markup_ind = 0;

    size_t ind = 0;
    if (n_raw < 512u) {
        ind = n_raw - 100u; /* exclude trailing garbage from classification */
    } else {
        ind = 512u;
    }

    /* sort the durations to find the shortest correlated interval */
    for (size_t i = 0; i < ind; i++) {
        for (size_t k = 0; k < BR_SEARCH_CLASSES; k++) {
            const float v = (float)br_abs32(data_raw[i]);
            if (classes[k].count == 0u) {
                classes[k].data = v;
                classes[k].count++;
                break;
            } else if (br_diff(v, classes[k].data) < (classes[k].data / 4.0f)) {
                classes[k].data += (v - classes[k].data) * 0.05f;
                classes[k].count++;
                break;
            }
        }
    }

    /* looking for the minimum te with an occurrence greater than BR_TE_MIN_COUNT */
    uint32_t te = BR_TE_LONG * 2u;
    bool te_ok = false;
    uint16_t gap_ind = 0;
    uint16_t gap_delta = 0;
    uint32_t gap = 0;
    int data_temp = 0;
    triada_binraw_type_t bin_raw_type = TRIADA_BINRAW_TYPE_UNKNOWN;

    /* sort by number of occurrences (reference bubble sort) */
    bool swap = true;
    while (swap) {
        swap = false;
        for (size_t i = 1; i < BR_SEARCH_CLASSES; i++) {
            if (classes[i].count > classes[i - 1].count) {
                float fdata = classes[i - 1].data;
                uint16_t fcount = classes[i - 1].count;
                classes[i - 1].data = classes[i].data;
                classes[i - 1].count = classes[i].count;
                classes[i].data = fdata;
                classes[i].count = fcount;
                swap = true;
            }
        }
    }

    if ((classes[0].count > BR_TE_MIN_COUNT) && (classes[1].count == 0u)) {
        /* only a preamble was captured */
        te = (uint32_t)classes[0].data;
        te_ok = true;
        gap = 0;
    } else {
        /* take the 2 most common durations, check that there are enough */
        if ((classes[0].count < BR_TE_MIN_COUNT) ||
            (classes[1].count < (BR_TE_MIN_COUNT >> 1))) {
            return false;
        }
        /* arrange the first 2 data values in ascending order */
        if (classes[0].data > classes[1].data) {
            float fdata = classes[1].data;
            classes[0].data = classes[1].data;
            classes[1].data = fdata;
        }
        /* determine the value to be corrected */
        for (uint8_t k = 1; k < 5; k++) {
            float delta = classes[1].data / (classes[0].data / (float)k);
            delta -= (float)(uint32_t)delta;
            if ((delta < 0.20f) || (delta > 0.80f)) {
                te = (uint32_t)classes[0].data / k;
                te_ok = true;
                break;
            }
        }
        if (!te_ok) {
            return false;
        }
        if (te == 0u) {
            return false;
        }

        /* looking for a gap */
        for (size_t k = 2; k < BR_SEARCH_CLASSES; k++) {
            if ((classes[k].count > 2u) && (classes[k].data > (float)gap)) {
                gap = (uint32_t)classes[k].data;
                gap_delta = (uint16_t)(gap / 5u);
            }
        }

        if ((gap / te) < 10u) {
            gap = 0; /* no gap > 10*TE */
            bin_raw_type = TRIADA_BINRAW_TYPE_NO_GAP;
        } else {
            bin_raw_type = TRIADA_BINRAW_TYPE_GAP;
            /* looking for the last occurrence of gap */
            size_t gi = n_raw - 1u;
            while ((gi > 0u) &&
                   (br_diff_i(br_abs32(data_raw[gi]), (int32_t)gap) > (float)gap_delta)) {
                gi--;
            }
            gap_ind = (uint16_t)gi;
        }
    }

    /* If there is a gap, split the signal relative to it, processing from the end. */
    if (bin_raw_type == TRIADA_BINRAW_TYPE_GAP) {
        if (gap_ind == 0u) {
            /* gap at sample 0: the reference loops with an unsigned underflow;
             * treat as unclassified gap (rejected). */
            return false;
        }
        ind = (size_t)BR_BUF_DATA_SIZE * 8u;
        uint16_t bit_count = 0;
        do {
            gap_ind--;
            data_temp = (int)br_roundf((float)data_raw[gap_ind] / (float)te);
            if (data_temp == 0) {
                bit_count++; /* noise in the packet */
            }
            const int32_t a = br_abs32((int32_t)data_temp);
            for (int32_t i = 0; i < a; i++) {
                bit_count++;
                if (ind != 0u) {
                    ind--;
                } else {
                    break;
                }
                br_set_bit_array(data_temp > 0, data, ind);
            }
            /* split into full bytes if a gap is caught */
            if (br_diff_i(br_abs32(data_raw[gap_ind]), (int32_t)gap) < (float)gap_delta) {
                markup[data_markup_ind].byte_bias = (uint16_t)(ind >> 3);
                markup[data_markup_ind].bit_count = bit_count;
                data_markup_ind++;
                bit_count = 0;

                if (data_markup_ind == BR_MAX_MARKUP_COUNT) {
                    break;
                }
                ind &= ~(size_t)7u; /* jump to the whole byte */
            }
        } while (gap_ind != 0u);

        if ((data_markup_ind != BR_MAX_MARKUP_COUNT) && (ind != 0u)) {
            markup[data_markup_ind].byte_bias = (uint16_t)(ind >> 3);
            markup[data_markup_ind].bit_count = bit_count;
            data_markup_ind++;
        }

        /* reset the classifier and classify the received chunks by bit length */
        memset(classes, 0, sizeof(classes));
        for (size_t i = 0; i < data_markup_ind; i++) {
            for (size_t k = 0; k < BR_SEARCH_CLASSES; k++) {
                if (classes[k].count == 0u) {
                    classes[k].data = (float)markup[i].bit_count;
                    classes[k].count++;
                    break;
                } else if (markup[i].bit_count == (uint16_t)classes[k].data) {
                    classes[k].count++;
                    break;
                }
            }
        }

        /* choose the bit length with the maximum repetition */
        data_temp = 0;
        for (size_t i = 0; i < BR_SEARCH_CLASSES; i++) {
            if ((classes[i].count > 1u) && ((float)data_temp < classes[i].data)) {
                data_temp = (int)classes[i].data;
            }
        }

        if (data_temp != 0) {
            /* check that data in transmission repeats every packet */
            for (size_t i = 0; i + 1u < data_markup_ind; i++) {
                if ((markup[i].bit_count == (uint16_t)data_temp) &&
                    (markup[i + 1u].bit_count == (uint16_t)data_temp)) {
                    const uint16_t byte_count = br_get_full_byte(markup[i].bit_count);
                    if (byte_count > 0u && byte_count <= BR_BUF_DATA_SIZE &&
                       memcmp(data + markup[i].byte_bias, data + markup[i + 1u].byte_bias,
                              (size_t)byte_count - 1u) == 0) {
                        /* place the valid chunk into element 0 */
                        markup[0].bit_count = markup[i].bit_count;
                        markup[0].byte_bias = markup[i].byte_bias;
                        markup[1].bit_count = 0; /* end marker */
                        markup[1].byte_bias = 0;
                        bin_raw_type = TRIADA_BINRAW_TYPE_GAP_RECURRING;
                        break;
                    }
                }
            }
        }

        if (bin_raw_type == TRIADA_BINRAW_TYPE_GAP) {
            /* check that a retry occurs every N packets */
            for (size_t i = 0; i + 2u < data_markup_ind; i++) {
                const uint16_t byte_count = br_get_full_byte(markup[i].bit_count);
                for (size_t y = i + 1u; y + 1u < data_markup_ind; y++) {
                    if (byte_count == br_get_full_byte(markup[y].bit_count) && byte_count > 0u &&
                       byte_count <= BR_BUF_DATA_SIZE &&
                       memcmp(data + markup[i].byte_bias, data + markup[y].byte_bias,
                              (size_t)byte_count - 1u) == 0 &&
                       memcmp(data + markup[i + 1u].byte_bias, data + markup[y + 1u].byte_bias,
                              (size_t)byte_count - 1u) == 0) {
                        br_markup_t markup_temp[BR_MAX_MARKUP_COUNT];
                        memcpy(markup_temp, markup, sizeof(markup_temp));
                        memset(markup, 0, BR_MAX_MARKUP_COUNT * sizeof(br_markup_t));
                        for (size_t index = i; index < y; index++) {
                            markup[index - i].bit_count = markup_temp[y - index - 1u].bit_count;
                            markup[index - i].byte_bias = markup_temp[y - index - 1u].byte_bias;
                        }
                        bin_raw_type = TRIADA_BINRAW_TYPE_GAP_ROLLING;
                        i = data_markup_ind;
                        break;
                    }
                }
            }
        }

        if (bin_raw_type == TRIADA_BINRAW_TYPE_GAP) {
            if (data_temp != 0) {
                br_markup_t markup_temp[BR_MAX_MARKUP_COUNT];
                memcpy(markup_temp, markup, sizeof(markup_temp));
                memset(markup, 0, BR_MAX_MARKUP_COUNT * sizeof(br_markup_t));
                const uint16_t byte_count = br_get_full_byte((uint16_t)data_temp);
                uint16_t index = 0;
                uint16_t it = BR_MAX_MARKUP_COUNT;
                do {
                    it--;
                    if (br_get_full_byte(markup_temp[it].bit_count) == byte_count) {
                        markup[index].bit_count = markup_temp[it].bit_count;
                        markup[index].byte_bias = markup_temp[it].byte_bias;
                        index++;
                        bin_raw_type = TRIADA_BINRAW_TYPE_GAP_UNKNOWN;
                    }
                } while (it != 0u);
            }
        }

        if (bin_raw_type == TRIADA_BINRAW_TYPE_GAP) {
            return false;
        }
    } else {
        /* no gap: decode the whole capture as run-length bits */
        ind = 0;
        for (size_t i = 0; i < n_raw; i++) {
            data_temp = (int)br_roundf((float)data_raw[i] / (float)te);
            if (data_temp == 0) {
                break; /* interval 2x shorter than TE: noise */
            }
            const int32_t a = br_abs32((int32_t)data_temp);
            for (int32_t k = 0; k < a; k++) {
                if (ind < (size_t)BR_BUF_DATA_SIZE * 8u) {
                    br_set_bit_array(data_temp > 0, data, ind);
                }
                ind++;
                if (ind == (size_t)BR_BUF_DATA_SIZE * 8u) {
                    i = n_raw;
                    break;
                }
            }
        }

        if (ind != 0u) {
            if (ind > (size_t)BR_BUF_DATA_SIZE * 8u) {
                ind = (size_t)BR_BUF_DATA_SIZE * 8u;
            }
            bin_raw_type = TRIADA_BINRAW_TYPE_NO_GAP;
            const uint16_t full = br_get_full_byte((uint16_t)ind);
            const uint8_t bit_bias = (uint8_t)((full << 3) - ind);
            /* right alignment */
            bool data_check = false;
            for (uint16_t i = 0; i < full; i++) {
                if (data[i] != 0u) {
                    data_check = true;
                    break;
                }
            }
            if (!data_check) {
                return false;
            }
            if (bit_bias != 0u) {
                for (uint16_t i = (uint16_t)(full - 1u); i > 0u; i--) {
                    data[i] = (uint8_t)((data[i - 1u] << (8u - bit_bias)) | (data[i] >> bit_bias));
                }
                data[0] = (uint8_t)(data[0] >> bit_bias);
            }
            markup[0].bit_count = (uint16_t)ind;
            markup[0].byte_bias = 0;
        } else {
            return false;
        }
    }

    if (detail != NULL) {
        uint16_t bits = 0;
        for (size_t i = 0; i < BR_MAX_MARKUP_COUNT; i++) {
            if (markup[i].bit_count == 0u) {
                break;
            }
            bits = (uint16_t)(bits + markup[i].bit_count);
        }
        detail->valid = true;
        detail->te_us = te;
        detail->type = bin_raw_type;
        detail->bits = bits;
        memcpy(detail->data, data, BR_BUF_DATA_SIZE);
        for (size_t i = 0; i < BR_MAX_MARKUP_COUNT; i++) {
            detail->markup[i].byte_bias = markup[i].byte_bias;
            detail->markup[i].bit_count = markup[i].bit_count;
        }
        detail->key_bits = markup[0].bit_count;
        const uint16_t full = br_get_full_byte(markup[0].bit_count);
        if (markup[0].byte_bias + full <= BR_BUF_DATA_SIZE && full > 0u) {
            detail->hash = br_add_bytes(data + markup[0].byte_bias, (size_t)full);
            const size_t ncopy = (full > sizeof(detail->key)) ? sizeof(detail->key) : (size_t)full;
            memcpy(detail->key, data + markup[0].byte_bias, ncopy);
        }
        (void)te_ok;
    }
    return true;
}

bool triada_binraw_check(const int32_t* data_raw, size_t count, triada_binraw_result_t* out) {
    uint8_t data[BR_BUF_DATA_SIZE];
    br_markup_t markup[BR_MAX_MARKUP_COUNT];
    triada_binraw_detail_t detail;
    bool ok = br_check_impl(data_raw, count, data, markup, &detail);
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        if (ok) {
            out->valid = detail.valid;
            out->te_us = detail.te_us;
            out->type = detail.type;
            out->bits = detail.bits;
        } else {
            out->type = TRIADA_BINRAW_TYPE_UNKNOWN;
        }
    } else if (!ok) {
        return false;
    }
    return ok;
}

bool triada_binraw_check_detail(
    const int32_t* data_raw,
    size_t count,
    triada_binraw_detail_t* out) {
    uint8_t data[BR_BUF_DATA_SIZE];
    br_markup_t markup[BR_MAX_MARKUP_COUNT];
    if (out == NULL) {
        return br_check_impl(data_raw, count, data, markup, NULL);
    }
    return br_check_impl(data_raw, count, data, markup, out);
}

const char* triada_binraw_type_name(triada_binraw_type_t type) {
    switch (type) {
    case TRIADA_BINRAW_TYPE_NO_GAP:
        return "NoGap";
    case TRIADA_BINRAW_TYPE_GAP:
        return "Gap";
    case TRIADA_BINRAW_TYPE_GAP_RECURRING:
        return "GapRecurring";
    case TRIADA_BINRAW_TYPE_GAP_ROLLING:
        return "GapRolling";
    case TRIADA_BINRAW_TYPE_GAP_UNKNOWN:
        return "GapUnknown";
    case TRIADA_BINRAW_TYPE_UNKNOWN:
    default:
        return "Unknown";
    }
}

/* ------------------------------------------------------------------ */
/* Streaming decoder (bin_raw.c feed + data_input_rssi)                */
/* ------------------------------------------------------------------ */

void triada_binraw_decoder_init(triada_binraw_decoder_t* d) {
    if (d == NULL) {
        return;
    }
    memset(d, 0, sizeof(*d));
    d->step = TRIADA_BINRAW_STEP_RESET;
    d->adaptive_threshold = TRIADA_BINRAW_THRESHOLD_RSSI;
}

void triada_binraw_decoder_reset(triada_binraw_decoder_t* d) {
    if (d == NULL) {
        return;
    }
    /* subghz_protocol_decoder_bin_raw_reset(): NoParse + data_raw_ind = 0. */
    d->step = TRIADA_BINRAW_STEP_NO_PARSE;
    d->data_raw_ind = 0u;
}

void triada_binraw_decoder_feed(triada_binraw_decoder_t* d, uint8_t level, uint32_t duration_us) {
    if (d == NULL) {
        return;
    }
    if (d->step == TRIADA_BINRAW_STEP_WRITE) {
        if (d->data_raw_ind == (size_t)BR_BUF_RAW_SIZE) {
            d->step = TRIADA_BINRAW_STEP_BUF_FULL;
        } else {
            d->data_raw[d->data_raw_ind++] =
                (level != 0u) ? (int32_t)duration_us : -(int32_t)duration_us;
        }
    }
}

bool triada_binraw_decoder_rssi(triada_binraw_decoder_t* d, float rssi_dbm) {
    if (d == NULL) {
        return false;
    }
    const float limit = d->adaptive_threshold + TRIADA_BINRAW_DELTA_RSSI;
    switch (d->step) {
    case TRIADA_BINRAW_STEP_RESET:
        if (rssi_dbm > limit) {
            d->data_raw_ind = 0u;
            memset(d->data_raw, 0, sizeof(d->data_raw));
            d->step = TRIADA_BINRAW_STEP_WRITE;
        } else {
            d->adaptive_threshold += (rssi_dbm - d->adaptive_threshold) * 0.2f;
        }
        return false;
    case TRIADA_BINRAW_STEP_BUF_FULL:
    case TRIADA_BINRAW_STEP_WRITE:
        if (rssi_dbm < limit) {
            d->step = TRIADA_BINRAW_STEP_RESET;
            if (d->data_raw_ind >= (size_t)TRIADA_BINRAW_MIN_DATA_COUNT) {
                uint8_t data[BR_BUF_DATA_SIZE];
                br_markup_t markup[BR_MAX_MARKUP_COUNT];
                if (br_check_impl(d->data_raw, d->data_raw_ind, data, markup, &d->result)) {
                    return true;
                }
            }
        }
        return false;
    case TRIADA_BINRAW_STEP_NO_PARSE:
    default:
        /* the reference restores Reset once the air is below the adaptive
         * threshold again */
        if (rssi_dbm < limit) {
            d->step = TRIADA_BINRAW_STEP_RESET;
        }
        return false;
    }
}
