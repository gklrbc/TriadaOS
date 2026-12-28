/* BLE app (NimBLE): device scan and advertising spam (Apple, Google,
 * Samsung, Microsoft, Random, All). */

#include "apps_internal.h"

#include <stdio.h>
#include <string.h>

#include "triada_ble.h"

#define BLE_MAX_DEVS 24

/* ------------------------------------------------------------------------- */
/* Root menu                                                                 */
/* ------------------------------------------------------------------------- */

enum { BLE_ITEM_SCAN = 0, BLE_ITEM_SPAM, BLE_ITEM_STATUS, BLE_ITEM_COUNT };

static TriadaList s_menu_list;
static char s_ble_status[40] = "not started";

static TriadaScreen* ble_scan_screen(void);
static TriadaScreen* ble_spam_screen(void);

static void ble_menu_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    ui_list_init(&s_menu_list, BLE_ITEM_COUNT, apps_rows(ui));
}

static bool ble_menu_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_menu_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_menu_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        switch((int)s_menu_list.sel) {
        case BLE_ITEM_SCAN:
            ui_push(ui, ble_scan_screen(), +1);
            return true;
        case BLE_ITEM_SPAM:
            ui_push(ui, ble_spam_screen(), +1);
            return true;
        case BLE_ITEM_STATUS: {
            bool ready = triada_ble_init();
            snprintf(s_ble_status, sizeof(s_ble_status), "%s", ready ? "NimBLE ready" : "init failed");
            triada_ui_toast(ui, s_ble_status);
            ui->dirty = true;
            return true;
        }
        default:
            return true;
        }
    }
    return false;
}

static void ble_menu_row(
    void* ctx,
    int index,
    bool selected,
    char* label,
    size_t label_cap,
    char* value,
    size_t value_cap,
    uint16_t* value_color) {
    TriadaUi* ui = (TriadaUi*)ctx;
    (void)selected;
    switch(index) {
    case BLE_ITEM_SCAN:
        snprintf(label, label_cap, "Scan devices");
        value[0] = '\0';
        break;
    case BLE_ITEM_SPAM:
        snprintf(label, label_cap, "BLE spam (popups)");
        value[0] = '\0';
        break;
    case BLE_ITEM_STATUS:
        snprintf(label, label_cap, "NimBLE host");
        if(triada_ble_is_ready()) {
            snprintf(value, value_cap, "ready");
            *value_color = ui->th->green;
        } else {
            snprintf(value, value_cap, "off");
            *value_color = ui->th->dim;
        }
        break;
    default:
        label[0] = '\0';
        break;
    }
}

static void ble_menu_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_menu_list, ble_menu_row, ui);
}

static const TriadaScreenOps k_ble_menu_ops = {
    .name = "ble-menu",
    .enter = ble_menu_enter,
    .input = ble_menu_input,
    .draw = ble_menu_draw,
};

static TriadaScreen k_ble_menu = {
    .ops = &k_ble_menu_ops,
    .title = "BLE",
    .hints = "UP/DW move   SEL open   hold UP back",
};

/* ------------------------------------------------------------------------- */
/* Scan                                                                      */
/* ------------------------------------------------------------------------- */

static triada_ble_dev_t s_devs[BLE_MAX_DEVS];
static int s_dev_count;
static TriadaList s_dev_list;
static char s_dev_note[56];

static void ble_scan_reload(TriadaUi* ui) {
    if(!triada_ble_init()) {
        s_dev_count = 0;
        snprintf(s_dev_note, sizeof(s_dev_note), "NimBLE init failed");
    } else {
        int n = triada_ble_scan(s_devs, BLE_MAX_DEVS, 3000);
        if(n < 0) {
            s_dev_count = 0;
            snprintf(s_dev_note, sizeof(s_dev_note), "Scan failed");
        } else {
            s_dev_count = n;
            if(n == 0) snprintf(s_dev_note, sizeof(s_dev_note), "No BLE devices found");
            else s_dev_note[0] = '\0';
        }
    }
    ui_list_init(&s_dev_list, s_dev_count, apps_rows(ui));
    if(ui) ui->dirty = true;
}

static void ble_scan_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    ble_scan_reload(ui);
}

static bool ble_scan_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_dev_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_dev_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        ble_scan_reload(ui);
        return true;
    }
    return false;
}

static void ble_scan_row(
    void* ctx,
    int index,
    bool selected,
    char* label,
    size_t label_cap,
    char* value,
    size_t value_cap,
    uint16_t* value_color) {
    TriadaUi* ui = (TriadaUi*)ctx;
    (void)selected;
    if(index < 0 || index >= s_dev_count) return;
    const triada_ble_dev_t* d = &s_devs[index];
    snprintf(label, label_cap, "%s", d->name[0] ? d->name : "(no name)");
    snprintf(value, value_cap, "%d dBm", (int)d->rssi);
    *value_color = d->rssi > -60 ? ui->th->green : (d->rssi > -75 ? ui->th->yellow : ui->th->dim);
}

static void ble_scan_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(s_dev_count == 0) {
        int nw = gfx_text_width(s_dev_note, th->font_text);
        gfx_text(c, (TRIADA_SCREEN_W - nw) / 2, r.y + r.h / 2 - 8, s_dev_note, th->font_text,
                 th->dim);
        return;
    }
    TriadaRect lr = r;
    lr.y += 4;
    lr.h -= 4;
    ui_list_draw(c, th, lr, &s_dev_list, ble_scan_row, ui);
}

static const TriadaScreenOps k_ble_scan_ops = {
    .name = "ble-scan",
    .enter = ble_scan_enter,
    .input = ble_scan_input,
    .draw = ble_scan_draw,
};

static TriadaScreen k_ble_scan = {
    .ops = &k_ble_scan_ops,
    .title = "BLE scan",
    .hints = "UP/DW scroll   SEL rescan   hold UP back",
};

static TriadaScreen* ble_scan_screen(void) {
    return &k_ble_scan;
}

/* ------------------------------------------------------------------------- */
/* Spam                                                                      */
/* ------------------------------------------------------------------------- */

enum { BLE_SPAM_STOP_ITEM = TRIADA_BLE_SPAM_MODE_COUNT, BLE_SPAM_ITEMS };

static TriadaList s_spam_list;
static int s_spam_active = -1;

static void ble_spam_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    triada_ble_init();
    s_spam_active = -1;
    ui_list_init(&s_spam_list, BLE_SPAM_ITEMS, apps_rows(ui));
}

static void ble_spam_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    if(s_spam_active >= 0) triada_ble_spam_stop();
    s_spam_active = -1;
}

static bool ble_spam_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_spam_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_spam_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        if(!triada_ble_init()) {
            triada_ui_toast(ui, "NimBLE init failed");
            return true;
        }
        int sel = s_spam_list.sel;
        if(sel == BLE_SPAM_STOP_ITEM || sel == s_spam_active) {
            triada_ble_spam_stop();
            s_spam_active = -1;
            triada_ui_toast(ui, "BLE spam stopped");
            ui->dirty = true;
            return true;
        }
        if(triada_ble_spam_start((triada_ble_spam_mode_t)sel, 200)) {
            s_spam_active = sel;
        } else {
            s_spam_active = -1;
            triada_ui_toast(ui, "BLE spam start failed");
        }
        ui->dirty = true;
        return true;
    }
    return false;
}

static void ble_spam_row(
    void* ctx,
    int index,
    bool selected,
    char* label,
    size_t label_cap,
    char* value,
    size_t value_cap,
    uint16_t* value_color) {
    TriadaUi* ui = (TriadaUi*)ctx;
    (void)selected;
    if(index < (int)TRIADA_BLE_SPAM_MODE_COUNT) {
        snprintf(label, label_cap, "%s",
                 triada_ble_spam_mode_name((triada_ble_spam_mode_t)index));
        if(index == s_spam_active) {
            snprintf(value, value_cap, "RUN");
            *value_color = ui->th->green;
        } else {
            value[0] = '\0';
        }
    } else {
        snprintf(label, label_cap, "Stop");
        value[0] = '\0';
    }
}

static void ble_spam_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_spam_list, ble_spam_row, ui);
}

static const TriadaScreenOps k_ble_spam_ops = {
    .name = "ble-spam",
    .enter = ble_spam_enter,
    .exit = ble_spam_exit,
    .input = ble_spam_input,
    .draw = ble_spam_draw,
};

static TriadaScreen k_ble_spam = {
    .ops = &k_ble_spam_ops,
    .title = "BLE spam",
    .hints = "UP/DW move   SEL start/stop   hold UP back",
};

static TriadaScreen* ble_spam_screen(void) {
    return &k_ble_spam;
}

/* ------------------------------------------------------------------------- */
/* Factory                                                                   */
/* ------------------------------------------------------------------------- */

TriadaScreen* app_ble_screen(void) {
    return &k_ble_menu;
}
