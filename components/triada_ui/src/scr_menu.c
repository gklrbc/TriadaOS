/* Application menu screen: a scrollable list built on the reusable list widget. */
#include "triada_ui_internal.h"

#include <stdio.h>

typedef struct {
    TriadaList list;
} MenuState;

static MenuState s_state;

static const TriadaAppId k_order[TRIADA_APP_COUNT] = {
    TRIADA_APP_SUBGHZ,
    TRIADA_APP_NRF24,
    TRIADA_APP_WIFI,
    TRIADA_APP_BLE,
    TRIADA_APP_IR,
    TRIADA_APP_FILES,
    TRIADA_APP_SYSTEM,
    TRIADA_APP_SELFTEST,
};

static int menu_rows(const TriadaUi* ui) {
    int rows = ui->settings.list_rows;
    if(rows < 4) rows = 4;
    if(rows > 8) rows = 8;
    return rows;
}

static void menu_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    int rows = menu_rows(ui);
    if(s_state.list.count != TRIADA_APP_COUNT || s_state.list.rows != rows) {
        int sel = s_state.list.sel;
        int top = s_state.list.top;
        ui_list_init(&s_state.list, TRIADA_APP_COUNT, rows);
        s_state.list.sel = sel;
        s_state.list.top = top;
        ui_list_fix(&s_state.list);
    }
}

static bool menu_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) {
        if(key == TRIADA_KEY_UP) {
            if(ui_list_move(&s_state.list, -1, false)) ui->dirty = true;
            return true;
        }
        if(key == TRIADA_KEY_DOWN) {
            if(ui_list_move(&s_state.list, +1, false)) ui->dirty = true;
            return true;
        }
        if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
            TriadaAppId app = k_order[s_state.list.sel];
            ui_push(ui, triada_ui_app_screen(app), +1);
            return true;
        }
    }
    return false;
}

static void menu_row(
    void* ctx,
    int index,
    bool selected,
    char* label,
    size_t label_cap,
    char* value,
    size_t value_cap,
    uint16_t* value_color) {
    (void)ctx;
    (void)selected;
    (void)value_color;
    snprintf(label, label_cap, "%s", triada_ui_app_title(k_order[index]));
    if(value_cap) value[0] = '\0';
}

static void menu_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_state.list, menu_row, NULL);
}

static const TriadaScreenOps k_menu_ops = {
    .name = "menu",
    .enter = menu_enter,
    .input = menu_input,
    .draw = menu_draw,
};

static TriadaScreen k_menu = {
    .ops = &k_menu_ops,
    .title = "Applications",
    .hints = "UP/DW move   SEL open   hold UP back",
    .state = &s_state,
};

TriadaScreen* scr_menu_get(void) {
    return &k_menu;
}
