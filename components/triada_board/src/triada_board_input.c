/* Input driver for the three Triada buttons (active low, internal pull-ups):
 *   UP  (GPIO16): short -> UP,    hold 500 ms -> BACK
 *   DW  (GPIO43): short -> DOWN,  hold -> DOWN repeat every 200 ms
 *   SEL (GPIO44): short -> OK,    hold 500 ms -> OK long
 *   SEL held + UP / DW          -> LEFT / RIGHT (order-independent chord)
 * Same gesture model as the proven Momentum target_input.c, delivered through
 * a small event queue that the main loop drains. */

#include "triada_board_internal.h"

#include <string.h>

#include <driver/gpio.h>
#include <esp_log.h>
#include <esp_timer.h>

static const char* TAG = "TriadaBoardInput";

#define PIN_BTN_UP 16
#define PIN_BTN_DOWN 43
#define PIN_BTN_OK 44

#define DEBOUNCE_POLLS 2U
#define LONG_PRESS_US 500000u
#define REPEAT_US 200000u

#define EVENT_QUEUE_LEN 16

typedef struct {
    TriadaKey key;
    TriadaKeyEvent ev;
} BoardEvent;

typedef struct {
    gpio_num_t gpio;
    bool raw_pressed;
    bool debounced_pressed;
    uint8_t debounce_polls;
    uint64_t press_started_us;
    bool long_press_sent;
    bool chord_used;
    uint64_t last_repeat_us;
} ButtonState;

static ButtonState s_up, s_down, s_ok;
static BoardEvent s_queue[EVENT_QUEUE_LEN];
static int s_head, s_tail;
static bool s_any_pressed;

static uint64_t now_us(void) {
    return (uint64_t)esp_timer_get_time();
}

static void push_event(TriadaKey key, TriadaKeyEvent ev) {
    int next = (s_head + 1) % EVENT_QUEUE_LEN;
    if(next == s_tail) return; /* queue full: drop newest */
    s_queue[s_head].key = key;
    s_queue[s_head].ev = ev;
    s_head = next;
}

static void button_init(ButtonState* btn, gpio_num_t gpio) {
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg);
    memset(btn, 0, sizeof(*btn));
    btn->gpio = gpio;
    btn->raw_pressed = (gpio_get_level(gpio) == 0);
    btn->debounced_pressed = btn->raw_pressed;
    btn->debounce_polls = DEBOUNCE_POLLS;
}

void board_input_init(void) {
    button_init(&s_up, (gpio_num_t)PIN_BTN_UP);
    button_init(&s_down, (gpio_num_t)PIN_BTN_DOWN);
    button_init(&s_ok, (gpio_num_t)PIN_BTN_OK);
    s_head = s_tail = 0;
    ESP_LOGI(TAG, "buttons ready (UP=%d DW=%d SEL=%d)", PIN_BTN_UP, PIN_BTN_DOWN, PIN_BTN_OK);
}

static bool ok_button_down(void) {
    return s_ok.debounced_pressed || (gpio_get_level(s_ok.gpio) == 0);
}

/* +1 press edge, -1 release edge, 0 otherwise. */
static int button_update(ButtonState* btn) {
    bool raw = (gpio_get_level(btn->gpio) == 0);
    if(raw == btn->raw_pressed) {
        if(btn->debounce_polls < DEBOUNCE_POLLS) btn->debounce_polls++;
    } else {
        btn->raw_pressed = raw;
        btn->debounce_polls = 1;
    }
    if(btn->debounce_polls < DEBOUNCE_POLLS) return 0;
    if(btn->debounced_pressed == btn->raw_pressed) return 0;
    btn->debounced_pressed = btn->raw_pressed;
    return btn->debounced_pressed ? 1 : -1;
}

static void poll_up(uint64_t now) {
    int edge = button_update(&s_up);
    if(edge == 1) {
        s_up.press_started_us = now;
        s_up.long_press_sent = false;
        s_up.chord_used = false;
        if(ok_button_down() && !s_ok.long_press_sent) {
            s_up.chord_used = true;
            s_ok.chord_used = true;
            push_event(TRIADA_KEY_LEFT, TRIADA_KEY_SHORT);
        }
    } else if(edge == -1) {
        if(s_up.chord_used) {
            s_up.chord_used = false;
        } else if(s_up.long_press_sent) {
            /* BACK was already delivered at the hold threshold */
        } else {
            push_event(TRIADA_KEY_UP, TRIADA_KEY_SHORT);
        }
    }
    if(s_up.debounced_pressed && !s_up.long_press_sent && !s_up.chord_used &&
       (now - s_up.press_started_us) >= LONG_PRESS_US) {
        s_up.long_press_sent = true;
        push_event(TRIADA_KEY_BACK, TRIADA_KEY_SHORT);
    }
}

static void poll_down(uint64_t now) {
    int edge = button_update(&s_down);
    if(edge == 1) {
        s_down.press_started_us = now;
        s_down.long_press_sent = false;
        s_down.chord_used = false;
        if(ok_button_down() && !s_ok.long_press_sent) {
            s_down.chord_used = true;
            s_ok.chord_used = true;
            push_event(TRIADA_KEY_RIGHT, TRIADA_KEY_SHORT);
        }
    } else if(edge == -1) {
        if(s_down.chord_used) {
            s_down.chord_used = false;
        } else if(s_down.long_press_sent) {
            /* repeat stream ends silently */
        } else {
            push_event(TRIADA_KEY_DOWN, TRIADA_KEY_SHORT);
        }
    }
    if(s_down.debounced_pressed && !s_down.chord_used) {
        uint64_t held = now - s_down.press_started_us;
        if(!s_down.long_press_sent && held >= LONG_PRESS_US) {
            s_down.long_press_sent = true;
            s_down.last_repeat_us = now;
            push_event(TRIADA_KEY_DOWN, TRIADA_KEY_REPEAT);
        } else if(s_down.long_press_sent && (now - s_down.last_repeat_us) >= REPEAT_US) {
            s_down.last_repeat_us = now;
            push_event(TRIADA_KEY_DOWN, TRIADA_KEY_REPEAT);
        }
    }
}

static void poll_ok(uint64_t now) {
    int edge = button_update(&s_ok);
    if(edge == 1) {
        s_ok.press_started_us = now;
        s_ok.long_press_sent = false;
        if(s_up.chord_used || s_down.chord_used) {
            s_ok.chord_used = true;
        } else {
            s_ok.chord_used = false;
            if(s_up.debounced_pressed && !s_up.long_press_sent) {
                s_ok.chord_used = true;
                s_up.chord_used = true;
                push_event(TRIADA_KEY_LEFT, TRIADA_KEY_SHORT);
            } else if(s_down.debounced_pressed && !s_down.long_press_sent) {
                s_ok.chord_used = true;
                s_down.chord_used = true;
                push_event(TRIADA_KEY_RIGHT, TRIADA_KEY_SHORT);
            }
        }
    } else if(edge == -1) {
        if(s_ok.chord_used) {
            s_ok.chord_used = false;
        } else if(s_ok.long_press_sent) {
            /* OK long already delivered */
        } else {
            push_event(TRIADA_KEY_OK, TRIADA_KEY_SHORT);
        }
    }
    if(s_ok.debounced_pressed && !s_ok.long_press_sent && !s_ok.chord_used &&
       (now - s_ok.press_started_us) >= LONG_PRESS_US) {
        s_ok.long_press_sent = true;
        push_event(TRIADA_KEY_OK, TRIADA_KEY_LONG);
    }
}

bool triada_board_poll_input(TriadaKey* key, TriadaKeyEvent* ev) {
    uint64_t now = now_us();
    poll_up(now);
    poll_down(now);
    poll_ok(now);

    bool any = s_up.debounced_pressed || s_down.debounced_pressed || s_ok.debounced_pressed;
    if(any && !s_any_pressed) {
        /* Record activity as soon as a key lands, before the event is consumed. */
        triada_board_activity();
    }
    s_any_pressed = any;

    if(s_tail == s_head) return false;
    if(key) *key = s_queue[s_tail].key;
    if(ev) *ev = s_queue[s_tail].ev;
    s_tail = (s_tail + 1) % EVENT_QUEUE_LEN;
    return true;
}
