/* System screen: battery, brightness, timeouts, storage, memory, version,
 * factory reset.  Lives on the list widget + the shared confirm dialog. */
#include "triada_ui_internal.h"

#include <stdio.h>
#include <string.h>

typedef enum {
    SYS_BATTERY = 0,
    SYS_THEME,
    SYS_BRIGHTNESS,
    SYS_DIM,
    SYS_SLEEP,
    SYS_ROWS,
    SYS_LOG,
    SYS_SD,
    SYS_MEM,
    SYS_VERSION,
    SYS_RESET,
    SYS_COUNT,
} SystemItem;

typedef struct {
    TriadaList list;
} SystemState;

static SystemState s_state;

static int system_rows(const TriadaUi* ui) {
    int rows = ui->settings.list_rows;
    if(rows < 4) rows = 4;
    if(rows > 8) rows = 8;
    return rows;
}

static void system_item_format(
    TriadaUi* ui,
    SystemItem item,
    char* label,
    size_t label_cap,
    char* value,
    size_t value_cap) {
    TriadaSdInfo sd;
    memset(&sd, 0, sizeof(sd));
    bool sd_ok = ui->p.get_sd_info ? ui->p.get_sd_info(ui->p.ctx, &sd) : false;

    switch(item) {
    case SYS_BATTERY: {
        int pct = -1;
        float v = 0.0f;
        bool ch = false;
        ui_get_battery(ui, &pct, &v, &ch);
        snprintf(label, label_cap, "Battery");
        if(pct >= 0)
            snprintf(value, value_cap, "%d%%  %.2fV%s", pct, (double)v, ch ? " +" : "");
        else
            snprintf(value, value_cap, "n/a");
        break;
    }
    case SYS_THEME:
        snprintf(label, label_cap, "Theme");
        snprintf(value, value_cap, "%s", ui->th ? ui->th->name : "dark-blue");
        break;
    case SYS_BRIGHTNESS:
        snprintf(label, label_cap, "Brightness");
        snprintf(value, value_cap, "%u%%", (unsigned)ui->settings.brightness);
        break;
    case SYS_DIM:
        snprintf(label, label_cap, "Dim after");
        if(ui->settings.dim_sec >= 60)
            snprintf(value, value_cap, "%umin", (unsigned)(ui->settings.dim_sec / 60u));
        else
            snprintf(value, value_cap, "%us", (unsigned)ui->settings.dim_sec);
        break;
    case SYS_SLEEP:
        snprintf(label, label_cap, "Sleep after");
        snprintf(value, value_cap, "%umin", (unsigned)(ui->settings.sleep_sec / 60u));
        break;
    case SYS_ROWS:
        snprintf(label, label_cap, "List rows");
        snprintf(value, value_cap, "%d", system_rows(ui));
        break;
    case SYS_LOG:
        snprintf(label, label_cap, "USB logs");
        snprintf(value, value_cap, "%s", triada_ui_log_level_name(ui->settings.log_level));
        break;
    case SYS_SD:
        snprintf(label, label_cap, "SD card");
        if(sd_ok && sd.present) {
            uint32_t tenths = (sd.free_mb * 10u + 512u) / 1024u;
            snprintf(value, value_cap, "%lu.%lu GB free", (unsigned long)(tenths / 10u),
                     (unsigned long)(tenths % 10u));
        } else {
            snprintf(value, value_cap, "no card");
        }
        break;
    case SYS_MEM: {
        uint32_t hf = 0, hl = 0, pf = 0;
        if(ui->p.get_mem) ui->p.get_mem(ui->p.ctx, &hf, &hl, &pf);
        snprintf(label, label_cap, "Memory");
        snprintf(value, value_cap, "%luK / %luM", (unsigned long)(hf / 1024u),
                 (unsigned long)(pf / (1024u * 1024u)));
        break;
    }
    case SYS_VERSION:
        snprintf(label, label_cap, "Version");
        snprintf(value, value_cap, "%s", ui->p.get_version ? ui->p.get_version(ui->p.ctx) : "?");
        break;
    case SYS_RESET:
        snprintf(label, label_cap, "Factory reset");
        snprintf(value, value_cap, "hold SEL");
        break;
    default:
        label[0] = '\0';
        value[0] = '\0';
        break;
    }
}

static void cycle_system_value(TriadaUi* ui, int delta) {
    TriadaSettings* s = &ui->settings;
    int sel = s_state.list.sel;
    switch((SystemItem)sel) {
    case SYS_THEME: {
        size_t n = 0;
        const TriadaTheme* const* list = triada_theme_list(&n);
        if(n == 0) return;
        int idx = 0;
        for(size_t i = 0; i < n; i++) {
            if(ui->th && strcmp(list[i]->name, ui->th->name) == 0) idx = (int)i;
        }
        idx = (idx + delta + (int)n) % (int)n;
        ui->th = list[idx];
        snprintf(s->theme, sizeof(s->theme), "%s", list[idx]->name);
        break;
    }
    case SYS_BRIGHTNESS: {
        static const uint8_t v[] = {20, 40, 60, 80, 100};
        int i = 0;
        for(int k = 0; k < 5; k++)
            if(v[k] == s->brightness) i = k;
        i = (i + delta + 5) % 5;
        s->brightness = v[i];
        break;
    }
    case SYS_DIM: {
        static const uint16_t v[] = {30, 60, 120, 180, 300, 600};
        int i = 3;
        for(int k = 0; k < 6; k++)
            if(v[k] == s->dim_sec) i = k;
        i = (i + delta + 6) % 6;
        s->dim_sec = v[i];
        break;
    }
    case SYS_SLEEP: {
        static const uint16_t v[] = {60, 120, 300, 600, 900, 1800};
        int i = 2;
        for(int k = 0; k < 6; k++)
            if(v[k] == s->sleep_sec) i = k;
        i = (i + delta + 6) % 6;
        s->sleep_sec = v[i];
        break;
    }
    case SYS_ROWS: {
        int r = system_rows(ui);
        r += delta;
        if(r < 4) r = 4;
        if(r > 8) r = 8;
        s->list_rows = (uint8_t)r;
        s_state.list.rows = r;
        ui_list_fix(&s_state.list);
        break;
    }
    case SYS_LOG: {
        int lv = ((int)s->log_level + delta + 5) % 5;
        s->log_level = (uint8_t)lv;
        break;
    }
    default:
        return;
    }
    if(ui->p.settings_changed) ui->p.settings_changed(ui->p.ctx, s);
    ui->dirty = true;
}

static void system_reset_confirmed(TriadaUi* ui, void* ctx) {
    (void)ctx;
    if(ui->p.factory_reset) ui->p.factory_reset(ui->p.ctx);
    ui->settings.brightness = 80;
    ui->settings.dim_sec = 180;
    ui->settings.sleep_sec = 300;
    ui->settings.list_rows = 7;
    ui->settings.log_level = 3;
    ui->th = triada_theme_by_name("dark-blue");
    snprintf(ui->settings.theme, sizeof(ui->settings.theme), "%s", ui->th->name);
    if(ui->p.settings_changed) ui->p.settings_changed(ui->p.ctx, &ui->settings);
    s_state.list.rows = system_rows(ui);
    ui_list_fix(&s_state.list);
    triada_ui_toast(ui, "Settings reset");
}

static void system_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    if(s_state.list.count != SYS_COUNT) {
        ui_list_init(&s_state.list, SYS_COUNT, system_rows(ui));
    } else {
        s_state.list.rows = system_rows(ui);
        ui_list_fix(&s_state.list);
    }
}

static bool system_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(key == TRIADA_KEY_UP && (ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT)) {
        if(ui_list_move(&s_state.list, -1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_DOWN && (ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT)) {
        if(ui_list_move(&s_state.list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        cycle_system_value(ui, +1);
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_LONG) {
        if(s_state.list.sel == SYS_RESET) {
            ui_confirm(
                ui,
                "Factory reset?",
                "All settings will be reset.",
                "reset",
                system_reset_confirmed,
                NULL);
        }
        return true;
    }
    if(key == TRIADA_KEY_LEFT && ev == TRIADA_KEY_SHORT) {
        cycle_system_value(ui, -1);
        return true;
    }
    if(key == TRIADA_KEY_RIGHT && ev == TRIADA_KEY_SHORT) {
        cycle_system_value(ui, +1);
        return true;
    }
    return false;
}

static void system_row(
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
    system_item_format(ui, (SystemItem)index, label, label_cap, value, value_cap);
    if(index == SYS_SD && strcmp(value, "no card") == 0) *value_color = ui->th->yellow;
    if(index == SYS_RESET) *value_color = ui->th->red;
}

static void system_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_state.list, system_row, ui);
}

static const TriadaScreenOps k_system_ops = {
    .name = "system",
    .enter = system_enter,
    .input = system_input,
    .draw = system_draw,
};

static TriadaScreen k_system = {
    .ops = &k_system_ops,
    .title = "System",
    .hints = "SEL change   hold SEL back",
    .state = &s_state,
};

TriadaScreen* scr_system_get(void) {
    return &k_system;
}
