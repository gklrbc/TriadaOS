/* Self-test screen: runs the platform self-test callback and shows a scrollable
 * report (OK/FAIL coloured). */
#include "triada_ui_internal.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    char text[1024];
    int off;
} SelftestState;

static SelftestState s_state;

static void selftest_run(TriadaUi* ui) {
    if(ui->p.self_test) {
        s_state.text[0] = '\0';
        ui->p.self_test(ui->p.ctx, s_state.text, sizeof(s_state.text));
    } else {
        snprintf(s_state.text, sizeof(s_state.text), "Self-test not available");
    }
    s_state.off = 0;
    ui->dirty = true;
}

static void selftest_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    selftest_run(ui);
}

static bool selftest_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(key == TRIADA_KEY_UP && (ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT)) {
        if(s_state.off > 0) {
            s_state.off--;
            ui->dirty = true;
        }
        return true;
    }
    if(key == TRIADA_KEY_DOWN && (ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT)) {
        s_state.off++;
        ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        selftest_run(ui);
        return true;
    }
    return false;
}

static void selftest_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int x = 8, y = r.y + 4, w = TRIADA_SCREEN_W - 16, h = r.h - 8;
    gfx_fill_round_rect(c, x, y, w, h, th->radius, th->surface);
    gfx_round_frame(c, x, y, w, h, th->radius, th->border);

    int total = 0;
    for(const char* q = s_state.text; *q; q++)
        if(*q == '\n') total++;
    if(s_state.text[0]) total++;

    const int line_h = 16;
    const int visible = (h - 10) / line_h;
    if(s_state.off > total - visible) s_state.off = total > visible ? total - visible : 0;
    if(s_state.off < 0) s_state.off = 0;

    int cur = 0;
    int ty = y + 5;
    const char* p = s_state.text;
    while(*p && cur < s_state.off + visible) {
        const char* nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if(cur >= s_state.off) {
            char buf[72];
            if(len >= sizeof(buf)) len = sizeof(buf) - 1;
            memcpy(buf, p, len);
            buf[len] = '\0';
            uint16_t col = th->text;
            if(strstr(buf, "FAIL") || buf[0] == '!') col = th->red;
            else if(strstr(buf, "OK") || buf[0] == '+') col = th->green;
            gfx_text_clip(c, 16, ty, TRIADA_SCREEN_W - 32, buf, th->font_text, col);
            ty += line_h;
        }
        cur++;
        p = nl ? nl + 1 : p + len;
    }
}

static const TriadaScreenOps k_selftest_ops = {
    .name = "selftest",
    .enter = selftest_enter,
    .input = selftest_input,
    .draw = selftest_draw,
};

static TriadaScreen k_selftest = {
    .ops = &k_selftest_ops,
    .title = "Self-test",
    .hints = "UP/DW scroll  SEL rerun  hold UP back",
    .state = &s_state,
};

TriadaScreen* scr_selftest_get(void) {
    return &k_selftest;
}
