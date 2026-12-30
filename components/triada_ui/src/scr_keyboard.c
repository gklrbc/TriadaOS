/* On-screen keyboard / text prompt: 10-column QWERTY character grid (qwe /
 * QWE / symbols) plus a control row (mode, DEL, SPACE, CLR, OK). Used for
 * editing wifi.txt and entering WiFi passwords on the device. */

#include "triada_ui_internal.h"

#include <stdio.h>
#include <string.h>

#define KB_MAX_LEN 64
#define KB_ROWS 4
#define KB_COLS 10
#define KB_CTRL_COLS 5
#define KB_ROWS_TOTAL (KB_ROWS + 1)

static const char* const k_keys[3][KB_ROWS] = {
    {"qwertyuiop", "asdfghjkl@", "zxcvbnm._-", "1234567890"},
    {"QWERTYUIOP", "ASDFGHJKL@", "ZXCVBNM._-", "1234567890"},
    {"!\"#$%&'()*", "+,-./:;<=>", "?@[\\]^_`{|", "0123456789"},
};
static const char* const k_mode_names[3] = {"qwe", "QWE", "sym"};
static const char* const k_ctrl_labels[KB_CTRL_COLS] = {"mode", "DEL", "SPACE", "CLR", "OK"};

typedef struct {
    char title[40];
    char text[KB_MAX_LEN + 1];
    size_t len;
    size_t max_len;
    bool password;
    int mode;
    int row;
    int col;
    UiTextDoneFn on_done;
    void* ctx;
} KbState;

static KbState s_kb;

static int kb_row_cols(int row) {
    return row < KB_ROWS ? KB_COLS : KB_CTRL_COLS;
}

static void kb_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
}

static void kb_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    /* Cancel (hold UP / core pop) drops the pending callback. */
    s_kb.on_done = NULL;
    s_kb.ctx = NULL;
}

static void kb_finish(TriadaUi* ui) {
    UiTextDoneFn cb = s_kb.on_done;
    void* ctx = s_kb.ctx;
    char text[KB_MAX_LEN + 1];
    memcpy(text, s_kb.text, s_kb.len + 1);
    text[s_kb.len] = '\0';
    ui_pop(ui);
    if(cb) cb(ui, text, ctx);
}

static void kb_activate(TriadaUi* ui) {
    if(s_kb.row < KB_ROWS) {
        char ch = k_keys[s_kb.mode][s_kb.row][s_kb.col];
        if(s_kb.len < s_kb.max_len) {
            s_kb.text[s_kb.len++] = ch;
            s_kb.text[s_kb.len] = '\0';
        }
        return;
    }
    switch(s_kb.col) {
    case 0:
        s_kb.mode = (s_kb.mode + 1) % 3;
        break;
    case 1:
        if(s_kb.len > 0) s_kb.text[--s_kb.len] = '\0';
        break;
    case 2:
        if(s_kb.len < s_kb.max_len) {
            s_kb.text[s_kb.len++] = ' ';
            s_kb.text[s_kb.len] = '\0';
        }
        break;
    case 3:
        s_kb.len = 0;
        s_kb.text[0] = '\0';
        break;
    default:
        kb_finish(ui);
        break;
    }
}

static bool kb_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_LONG) {
        kb_finish(ui);
        return true;
    }
    if(ev != TRIADA_KEY_SHORT && ev != TRIADA_KEY_REPEAT) return false;
    switch(key) {
    case TRIADA_KEY_UP:
        s_kb.row = (s_kb.row + KB_ROWS_TOTAL - 1) % KB_ROWS_TOTAL;
        if(s_kb.col >= kb_row_cols(s_kb.row)) s_kb.col = kb_row_cols(s_kb.row) - 1;
        ui->dirty = true;
        return true;
    case TRIADA_KEY_DOWN:
        s_kb.row = (s_kb.row + 1) % KB_ROWS_TOTAL;
        if(s_kb.col >= kb_row_cols(s_kb.row)) s_kb.col = kb_row_cols(s_kb.row) - 1;
        ui->dirty = true;
        return true;
    case TRIADA_KEY_LEFT: {
        int w = kb_row_cols(s_kb.row);
        s_kb.col = (s_kb.col + w - 1) % w;
        ui->dirty = true;
        return true;
    }
    case TRIADA_KEY_RIGHT: {
        int w = kb_row_cols(s_kb.row);
        s_kb.col = (s_kb.col + 1) % w;
        ui->dirty = true;
        return true;
    }
    case TRIADA_KEY_OK:
        if(ev == TRIADA_KEY_SHORT) {
            kb_activate(ui);
            ui->dirty = true;
        }
        return true;
    default:
        return false;
    }
}

static void kb_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);

    /* text field */
    const int fx = 6, fy = r.y + 2, fw = TRIADA_SCREEN_W - 12, fh = 22;
    gfx_fill_round_rect(c, fx, fy, fw, fh, th->radius, th->surface);
    gfx_round_frame(c, fx, fy, fw, fh, th->radius, th->accent);

    char shown[KB_MAX_LEN + 1];
    if(s_kb.password) {
        size_t n = s_kb.len > KB_MAX_LEN ? KB_MAX_LEN : s_kb.len;
        memset(shown, '*', n);
        shown[n] = '\0';
    } else {
        snprintf(shown, sizeof(shown), "%s", s_kb.text);
    }
    char with_cursor[KB_MAX_LEN + 3];
    snprintf(with_cursor, sizeof(with_cursor), "%s_", shown);
    const int maxw = fw - 24;
    const char* p = with_cursor;
    while(*p && gfx_text_width(p, th->font_text) > maxw) p++;
    gfx_text_clip(c, fx + 8, fy + 3, maxw, p, th->font_text, th->text);

    /* character grid: 10 columns x 4 rows */
    const int gx = 10, gy = r.y + 28, kw = 30, kh = 20;
    for(int row = 0; row < KB_ROWS; row++) {
        for(int col = 0; col < KB_COLS; col++) {
            int x = gx + col * kw, y = gy + row * kh;
            bool sel = (s_kb.row == row && s_kb.col == col);
            uint16_t bg = sel ? th->accent : th->surface;
            gfx_fill_round_rect(c, x + 1, y + 1, kw - 2, kh - 2, th->radius_row, bg);
            char ch[2] = {k_keys[s_kb.mode][row][col], '\0'};
            int cw = gfx_text_width(ch, th->font_text);
            gfx_text(c, x + (kw - cw) / 2, y + 3, ch, th->font_text, th->text);
        }
    }

    /* control row: mode / DEL / SPACE / CLR / OK */
    const int cy0 = gy + KB_ROWS * kh + 4;
    const int cwcell = 60;
    for(int col = 0; col < KB_CTRL_COLS; col++) {
        int x = gx + col * cwcell, y = cy0;
        bool sel = (s_kb.row == KB_ROWS && s_kb.col == col);
        uint16_t bg = sel ? th->accent : (col == 4 ? th->accent_lo : th->surface2);
        gfx_fill_round_rect(c, x + 1, y, cwcell - 2, kh - 1, th->radius_row, bg);
        const char* lab = col == 0 ? k_mode_names[s_kb.mode] : k_ctrl_labels[col];
        int lw = gfx_text_width(lab, th->font_text);
        gfx_text(c, x + (cwcell - lw) / 2, y + 3, lab, th->font_text, th->text);
    }
}

static const TriadaScreenOps k_kb_ops = {
    .name = "keyboard",
    .enter = kb_enter,
    .exit = kb_exit,
    .input = kb_input,
    .draw = kb_draw,
};

static TriadaScreen k_kb = {
    .ops = &k_kb_ops,
    .title = "Input",
    .hints = "SEL type  hold SEL ok  hold UP back",
};

TriadaScreen* scr_keyboard_get(void) {
    return &k_kb;
}

void ui_text_input(
    TriadaUi* ui,
    const char* title,
    const char* initial,
    bool password,
    size_t max_len,
    UiTextDoneFn on_done,
    void* ctx) {
    if(!ui) return;
    memset(&s_kb, 0, sizeof(s_kb));
    snprintf(s_kb.title, sizeof(s_kb.title), "%s", title ? title : "Input");
    if(max_len < 1) max_len = 1;
    if(max_len > KB_MAX_LEN) max_len = KB_MAX_LEN;
    s_kb.max_len = max_len;
    s_kb.password = password;
    s_kb.on_done = on_done;
    s_kb.ctx = ctx;
    s_kb.mode = 0;
    s_kb.row = 0;
    s_kb.col = 0;
    if(initial) {
        size_t n = strlen(initial);
        if(n > s_kb.max_len) n = s_kb.max_len;
        memcpy(s_kb.text, initial, n);
        s_kb.len = n;
        s_kb.text[n] = '\0';
    }
    k_kb.title = s_kb.title;
    ui_push(ui, &k_kb, +1);
}
