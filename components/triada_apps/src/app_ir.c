/* Infrared app: learn a remote (RMT RX + protocol decode), resend/save to a
 * Flipper .ir library on SD (/ext/infrared), browse and transmit saved
 * signals, Universal remotes (Momentum IR libraries baked into flash, brute
 * force per button) and the IR jammer (carrier / modulated). */

#include "apps_internal.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "triada_board.h"
#include "triada_ir.h"

#define IR_DIR "/sdcard/infrared"
#define IR_MAX_SIGS 24
#define IR_MAX_FILES 32
#define IR_FILE_MAX 16384
#define IR_RX_BUF 512

/* ------------------------------------------------------------------------- */
/* Shared state + helpers                                                    */
/* ------------------------------------------------------------------------- */

static triada_ir_signal_t s_last;
static bool s_last_valid;
static int s_learn_count;

static void ir_last_clear(void) {
    if(s_last_valid) {
        triada_ir_signal_free(&s_last);
        s_last_valid = false;
    }
}

static uint8_t ir_repeats(const triada_ir_signal_t* sig) {
    triada_ir_protocol_t p = triada_ir_protocol_by_name(sig->protocol);
    uint8_t rep = triada_ir_protocol_repeat_min(p);
    return rep < 1 ? 1 : rep;
}

static void ir_send_sig(TriadaUi* ui, const triada_ir_signal_t* sig) {
    if(!sig) return;
    bool ok = triada_ir_tx_send_signal(sig, ir_repeats(sig));
    triada_ui_toast(ui, ok ? "IR sent" : "IR send failed");
}

static void ir_save_signal(TriadaUi* ui, triada_ir_signal_t* sig) {
    if(!sig) {
        triada_ui_toast(ui, "Nothing learned yet");
        return;
    }
    if(!triada_board_sd_present()) {
        triada_ui_toast(ui, "No SD card");
        return;
    }
    mkdir(IR_DIR, 0777);

    char path[128];
    int idx = 1;
    for(; idx < 100; idx++) {
        snprintf(path, sizeof(path), "%s/learned_%02d.ir", IR_DIR, idx);
        FILE* probe = fopen(path, "rb");
        if(!probe) break;
        fclose(probe);
    }
    if(idx >= 100) {
        triada_ui_toast(ui, "Too many learned files");
        return;
    }
    char* text = (char*)malloc(2048);
    if(!text) return;
    size_t n = triada_ir_file_serialize(sig, 1, text, 2048);
    if(n == 0) {
        free(text);
        triada_ui_toast(ui, "Serialize failed");
        return;
    }
    FILE* f = fopen(path, "wb");
    if(!f) {
        free(text);
        triada_ui_toast(ui, "Cannot write SD");
        return;
    }
    fwrite(text, 1, n, f);
    fclose(f);
    free(text);
    char msg[48];
    snprintf(msg, sizeof(msg), "Saved learned_%02d.ir", idx);
    triada_ui_toast(ui, msg);
}

/* ------------------------------------------------------------------------- */
/* Root menu                                                                 */
/* ------------------------------------------------------------------------- */

enum {
    IR_ITEM_LEARN = 0,
    IR_ITEM_SAVED,
    IR_ITEM_UNIVERSAL,
    IR_ITEM_JAMMER,
    IR_ITEM_LAST,
    IR_ITEM_COUNT
};

static TriadaList s_menu_list;

static TriadaScreen* ir_learn_screen(void);
static TriadaScreen* ir_files_screen(void);
static TriadaScreen* ir_univ_cats_screen(void);
static TriadaScreen* ir_jammer_screen(void);

static void ir_menu_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    ui_list_init(&s_menu_list, IR_ITEM_COUNT, apps_rows(ui));
}

static bool ir_menu_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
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
        case IR_ITEM_LEARN:
            ui_push(ui, ir_learn_screen(), +1);
            return true;
        case IR_ITEM_SAVED:
            ui_push(ui, ir_files_screen(), +1);
            return true;
        case IR_ITEM_UNIVERSAL:
            ui_push(ui, ir_univ_cats_screen(), +1);
            return true;
        case IR_ITEM_JAMMER:
            ui_push(ui, ir_jammer_screen(), +1);
            return true;
        case IR_ITEM_LAST:
            if(s_last_valid) ir_send_sig(ui, &s_last);
            else triada_ui_toast(ui, "Nothing learned yet");
            return true;
        default:
            return true;
        }
    }
    return false;
}

static void ir_menu_row(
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
    case IR_ITEM_LEARN:
        snprintf(label, label_cap, "Learn remote");
        value[0] = '\0';
        break;
    case IR_ITEM_SAVED:
        snprintf(label, label_cap, "Saved remotes (.ir)");
        value[0] = '\0';
        break;
    case IR_ITEM_UNIVERSAL:
        snprintf(label, label_cap, "Universal remotes");
        value[0] = '\0';
        break;
    case IR_ITEM_JAMMER:
        snprintf(label, label_cap, "IR jammer");
        value[0] = '\0';
        break;
    case IR_ITEM_LAST:
        snprintf(label, label_cap, "Send last learned");
        if(s_last_valid) {
            snprintf(value, value_cap, "%s", s_last.protocol);
            *value_color = ui->th->green;
        } else {
            snprintf(value, value_cap, "none");
            *value_color = ui->th->dim;
        }
        break;
    default:
        label[0] = '\0';
        break;
    }
}

static void ir_menu_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_menu_list, ir_menu_row, ui);
}

static const TriadaScreenOps k_ir_menu_ops = {
    .name = "ir-menu",
    .enter = ir_menu_enter,
    .input = ir_menu_input,
    .draw = ir_menu_draw,
};

static TriadaScreen k_ir_menu = {
    .ops = &k_ir_menu_ops,
    .title = "Infrared",
    .hints = "UP/DW move   SEL open   hold UP back",
};

/* ------------------------------------------------------------------------- */
/* Learn screen                                                              */
/* ------------------------------------------------------------------------- */

static uint16_t s_rx_buf[IR_RX_BUF];
static bool s_learn_got;
static bool s_learn_ovf;
static bool s_learn_rx_ok;
static uint32_t s_learn_poll_ms;

static void ir_learn_start(void) {
    s_learn_got = false;
    s_learn_ovf = false;
    s_learn_poll_ms = 0;
    s_learn_rx_ok = triada_ir_rx_start();
}

static void ir_learn_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    ir_learn_start();
    if(!s_learn_rx_ok) triada_ui_toast(ui, "IR RX start failed");
    ui->dirty = true;
}

static void ir_learn_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    triada_ir_rx_stop();
}

static bool ir_learn_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    if(s_learn_got || !s_learn_rx_ok) return false;
    if(s_learn_poll_ms != 0 && (now_ms - s_learn_poll_ms) < 80u) return false;
    s_learn_poll_ms = now_ms;

    bool ovf = false;
    size_t n = triada_ir_rx_poll(s_rx_buf, IR_RX_BUF, &ovf);
    if(n == 0) return false;

    triada_ir_rx_stop();
    s_learn_rx_ok = false;
    ir_last_clear();
    if(triada_ir_decode(s_rx_buf, n, &s_last)) {
        s_last_valid = true;
        s_learn_count++;
        if(!s_last.name[0]) snprintf(s_last.name, sizeof(s_last.name), "remote %d", s_learn_count);
        s_learn_got = true;
        s_learn_ovf = ovf;
        char msg[48];
        snprintf(msg, sizeof(msg), "Captured %s", s_last.protocol);
        triada_ui_toast(ui, msg);
    } else {
        triada_ui_toast(ui, "IR decode failed");
        ir_learn_start();
    }
    return true;
}

static bool ir_learn_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(!s_learn_got) return false;
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        ir_send_sig(ui, &s_last);
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_LONG) {
        ir_save_signal(ui, &s_last);
        return true;
    }
    if(key == TRIADA_KEY_LEFT && ev == TRIADA_KEY_SHORT) {
        ir_learn_start();
        if(!s_learn_rx_ok) triada_ui_toast(ui, "IR RX start failed");
        ui->dirty = true;
        return true;
    }
    return false;
}

static void ir_field(TriadaCanvas* c, const TriadaTheme* th, int x, int y, const char* k, const char* v) {
    gfx_text(c, x, y, k, th->font_text, th->dim);
    gfx_text(c, x + 92, y, v, th->font_text, th->text);
}

static void ir_learn_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int x = 10, y = r.y + 6, w = TRIADA_SCREEN_W - 20, h = r.h - 12;
    gfx_fill_round_rect(c, x, y, w, h, th->radius, th->surface);
    gfx_round_frame(c, x, y, w, h, th->radius, th->border);

    if(!s_learn_got) {
        const char* t1 = s_learn_rx_ok ? "Waiting for IR signal..." : "IR receiver unavailable";
        int w1 = gfx_text_width(t1, th->font_title);
        gfx_text(c, (TRIADA_SCREEN_W - w1) / 2, y + 30, t1, th->font_title,
                 s_learn_rx_ok ? th->text : th->red);
        const char* t2 = "Point the remote at the receiver";
        int w2 = gfx_text_width(t2, th->font_text);
        gfx_text(c, (TRIADA_SCREEN_W - w2) / 2, y + 62, t2, th->font_text, th->dim);
        return;
    }

    gfx_text_clip(c, x + 12, y + 8, w - 24, s_last.name, th->font_title, th->accent_hi);
    gfx_hline(c, x + 12, y + 34, w - 24, th->border);
    int ty = y + 41;
    char buf[48];
    ir_field(c, th, x + 14, ty, "Protocol", s_last.protocol);
    ty += 17;
    if(s_last.type == TRIADA_IR_TYPE_PARSED) {
        snprintf(buf, sizeof(buf), "0x%02lX", (unsigned long)s_last.address);
        ir_field(c, th, x + 14, ty, "Address", buf);
        ty += 17;
        snprintf(buf, sizeof(buf), "0x%02lX", (unsigned long)s_last.command);
        ir_field(c, th, x + 14, ty, "Command", buf);
    } else {
        snprintf(buf, sizeof(buf), "%u timings", (unsigned)s_last.raw_count);
        ir_field(c, th, x + 14, ty, "RAW data", buf);
        ty += 17;
        snprintf(buf, sizeof(buf), "%u Hz", (unsigned)s_last.frequency);
        ir_field(c, th, x + 14, ty, "Carrier", buf);
    }
    if(s_learn_ovf) {
        gfx_text(c, x + 14, y + h - 18, "Frame was truncated", th->font_text, th->yellow);
    }
}

static const TriadaScreenOps k_ir_learn_ops = {
    .name = "ir-learn",
    .enter = ir_learn_enter,
    .exit = ir_learn_exit,
    .input = ir_learn_input,
    .draw = ir_learn_draw,
    .tick = ir_learn_tick,
};

static TriadaScreen k_ir_learn = {
    .ops = &k_ir_learn_ops,
    .title = "Learn IR",
    .hints = "SEL send  hold SEL save  LEFT new  hold UP back",
};

static TriadaScreen* ir_learn_screen(void) {
    return &k_ir_learn;
}

/* ------------------------------------------------------------------------- */
/* Saved .ir files                                                           */
/* ------------------------------------------------------------------------- */

static char s_files[IR_MAX_FILES][48];
static int s_file_count;
static TriadaList s_files_list;
static char s_files_note[64];
static char s_sigs_title[48];
static char s_detail_title[40];

static bool ends_with_ir(const char* s) {
    size_t n = strlen(s);
    if(n < 3) return false;
    const char* e = s + n - 3;
    return e[0] == '.' && (e[1] == 'i' || e[1] == 'I') && (e[2] == 'r' || e[2] == 'R');
}

static TriadaScreen* ir_signals_screen(void);

static void ir_files_reload(TriadaUi* ui) {
    s_file_count = 0;
    s_files_note[0] = '\0';
    if(!triada_board_sd_present()) {
        snprintf(s_files_note, sizeof(s_files_note), "No SD card");
    } else {
        DIR* d = opendir(IR_DIR);
        if(!d) {
            snprintf(s_files_note, sizeof(s_files_note), "No %s folder", IR_DIR);
        } else {
            struct dirent* e;
            while((e = readdir(d)) != NULL && s_file_count < IR_MAX_FILES) {
                if(!ends_with_ir(e->d_name)) continue;
                snprintf(s_files[s_file_count], sizeof(s_files[0]), "%.47s", e->d_name);
                s_file_count++;
            }
            closedir(d);
            if(s_file_count == 0) snprintf(s_files_note, sizeof(s_files_note), "No .ir files in /ext/infrared");
        }
    }
    ui_list_init(&s_files_list, s_file_count, apps_rows(ui));
    if(ui) ui->dirty = true;
}

static void ir_files_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    ir_files_reload(ui);
}

static bool ir_files_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_files_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_files_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        if(s_file_count == 0) {
            ir_files_reload(ui);
            return true;
        }
        snprintf(s_sigs_title, sizeof(s_sigs_title), "%.30s", s_files[s_files_list.sel]);
        ui_push(ui, ir_signals_screen(), +1);
        return true;
    }
    return false;
}

static void ir_files_row(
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
    if(index < 0 || index >= s_file_count) return;
    snprintf(label, label_cap, "%s", s_files[index]);
    value[0] = '\0';
}

static void ir_files_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(s_file_count == 0) {
        int nw = gfx_text_width(s_files_note, th->font_text);
        gfx_text(c, (TRIADA_SCREEN_W - nw) / 2, r.y + r.h / 2 - 8, s_files_note, th->font_text,
                 th->dim);
        return;
    }
    TriadaRect lr = r;
    lr.y += 4;
    lr.h -= 4;
    ui_list_draw(c, th, lr, &s_files_list, ir_files_row, ui);
}

static const TriadaScreenOps k_ir_files_ops = {
    .name = "ir-files",
    .enter = ir_files_enter,
    .input = ir_files_input,
    .draw = ir_files_draw,
};

static TriadaScreen k_ir_files = {
    .ops = &k_ir_files_ops,
    .title = "Saved remotes",
    .hints = "UP/DW move   SEL open   hold UP back",
};

static TriadaScreen* ir_files_screen(void) {
    return &k_ir_files;
}

/* ------------------------------------------------------------------------- */
/* Signals inside one .ir file + detail                                      */
/* ------------------------------------------------------------------------- */

static triada_ir_signal_t s_sigs[IR_MAX_SIGS];
static int s_sig_count;
static bool s_sigs_loaded;
static TriadaList s_sigs_list;
static char s_sigs_note[64];
static char* s_file_text;
static int s_detail_idx;

static TriadaScreen* ir_detail_screen(void);

static void ir_sigs_unload(void) {
    if(!s_sigs_loaded) return;
    for(int i = 0; i < s_sig_count; i++) triada_ir_signal_free(&s_sigs[i]);
    s_sig_count = 0;
    s_sigs_loaded = false;
}

static void ir_sigs_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    ir_sigs_unload();
    s_sigs_note[0] = '\0';
    s_file_text = (char*)malloc(IR_FILE_MAX + 1);
    if(!s_file_text) {
        snprintf(s_sigs_note, sizeof(s_sigs_note), "Out of memory");
        ui_list_init(&s_sigs_list, 0, apps_rows(ui));
        return;
    }
    char path[160];
    snprintf(path, sizeof(path), "%s/%s", IR_DIR, s_sigs_title);
    FILE* f = fopen(path, "rb");
    if(!f) {
        snprintf(s_sigs_note, sizeof(s_sigs_note), "Cannot open file");
        free(s_file_text);
        s_file_text = NULL;
        ui_list_init(&s_sigs_list, 0, apps_rows(ui));
        return;
    }
    size_t n = fread(s_file_text, 1, IR_FILE_MAX, f);
    fclose(f);
    s_file_text[n] = '\0';
    size_t skipped = 0;
    s_sig_count = (int)triada_ir_file_parse_ex(s_file_text, n, s_sigs, IR_MAX_SIGS, &skipped);
    free(s_file_text);
    s_file_text = NULL;
    s_sigs_loaded = true;
    if(s_sig_count == 0) snprintf(s_sigs_note, sizeof(s_sigs_note), "No supported signals");
    ui_list_init(&s_sigs_list, s_sig_count, apps_rows(ui));
    if(ui) ui->dirty = true;
}

static void ir_sigs_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    ir_sigs_unload();
}

static bool ir_sigs_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_sigs_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_sigs_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        /* SEL transmits the highlighted signal right away (no details card). */
        if(s_sig_count == 0) return true;
        int sel = s_sigs_list.sel;
        if(sel < 0 || sel >= s_sig_count) return true;
        ir_send_sig(ui, &s_sigs[sel]);
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_LONG) {
        /* Hold SEL still opens the details card (protocol / address / raw). */
        if(s_sig_count == 0) return true;
        int sel = s_sigs_list.sel;
        if(sel < 0 || sel >= s_sig_count) return true;
        s_detail_idx = sel;
        snprintf(s_detail_title, sizeof(s_detail_title), "%.18s", s_sigs[s_detail_idx].name);
        ui_push(ui, ir_detail_screen(), +1);
        return true;
    }
    return false;
}

static void ir_sigs_row(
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
    if(index < 0 || index >= s_sig_count) return;
    snprintf(label, label_cap, "%s", s_sigs[index].name[0] ? s_sigs[index].name : "(unnamed)");
    snprintf(value, value_cap, "%s", s_sigs[index].protocol);
    *value_color = ui->th->accent_hi;
}

static void ir_sigs_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    if(s_sig_count == 0) {
        int nw = gfx_text_width(s_sigs_note, th->font_text);
        gfx_text(c, (TRIADA_SCREEN_W - nw) / 2, r.y + r.h / 2 - 8, s_sigs_note, th->font_text,
                 th->dim);
        return;
    }
    TriadaRect lr = r;
    lr.y += 4;
    lr.h -= 4;
    ui_list_draw(c, th, lr, &s_sigs_list, ir_sigs_row, ui);
}

static const TriadaScreenOps k_ir_sigs_ops = {
    .name = "ir-signals",
    .enter = ir_sigs_enter,
    .exit = ir_sigs_exit,
    .input = ir_sigs_input,
    .draw = ir_sigs_draw,
};

static TriadaScreen k_ir_sigs = {
    .ops = &k_ir_sigs_ops,
    .title = "",
    .hints = "SEL send  hold SEL details  hold UP back",
};

static TriadaScreen* ir_signals_screen(void) {
    k_ir_sigs.title = s_sigs_title;
    return &k_ir_sigs;
}

/* ---- detail ---- */

static bool ir_detail_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        if(s_detail_idx >= 0 && s_detail_idx < s_sig_count) ir_send_sig(ui, &s_sigs[s_detail_idx]);
        return true;
    }
    return false;
}

static void ir_detail_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int x = 10, y = r.y + 6, w = TRIADA_SCREEN_W - 20, h = r.h - 12;
    gfx_fill_round_rect(c, x, y, w, h, th->radius, th->surface);
    gfx_round_frame(c, x, y, w, h, th->radius, th->border);
    if(s_detail_idx < 0 || s_detail_idx >= s_sig_count) return;
    const triada_ir_signal_t* s = &s_sigs[s_detail_idx];

    gfx_text_clip(c, x + 12, y + 8, w - 24, s->name[0] ? s->name : "(unnamed)", th->font_title,
                  th->accent_hi);
    gfx_hline(c, x + 12, y + 34, w - 24, th->border);
    char buf[48];
    int ty = y + 41;
    ir_field(c, th, x + 14, ty, "Protocol", s->protocol);
    ty += 17;
    if(s->type == TRIADA_IR_TYPE_PARSED) {
        snprintf(buf, sizeof(buf), "0x%02lX", (unsigned long)s->address);
        ir_field(c, th, x + 14, ty, "Address", buf);
        ty += 17;
        snprintf(buf, sizeof(buf), "0x%02lX", (unsigned long)s->command);
        ir_field(c, th, x + 14, ty, "Command", buf);
    } else {
        snprintf(buf, sizeof(buf), "%u timings", (unsigned)s->raw_count);
        ir_field(c, th, x + 14, ty, "RAW data", buf);
        ty += 17;
        snprintf(buf, sizeof(buf), "%u Hz", (unsigned)s->frequency);
        ir_field(c, th, x + 14, ty, "Carrier", buf);
    }
}

static const TriadaScreenOps k_ir_detail_ops = {
    .name = "ir-detail",
    .input = ir_detail_input,
    .draw = ir_detail_draw,
};

static TriadaScreen k_ir_detail = {
    .ops = &k_ir_detail_ops,
    .title = "",
    .hints = "SEL send   hold UP back",
};

static TriadaScreen* ir_detail_screen(void) {
    k_ir_detail.title = s_detail_title;
    return &k_ir_detail;
}

/* ------------------------------------------------------------------------- */
/* Universal remotes (Momentum universal libraries baked into the firmware)  */
/* ------------------------------------------------------------------------- */

#define IR_UNIV_MAX_CANDS 512
#define IR_UNIV_MAX_CATS 16

/* Send cadence for the brute-force sweep: Slow leaves time to watch the
 * device react (pause on the right signal), Fast is a quick sweep, Turbo
 * fires back-to-back (every encoded frame carries its own inter-frame gap). */
typedef struct {
    const char* label;
    uint16_t step_ms;
} ir_univ_speed_t;

static const ir_univ_speed_t k_univ_speeds[] = {
    {"Slow 0.8s", 800},
    {"Fast 0.3s", 300},
    {"Turbo", 0},
};
#define IR_UNIV_SPEED_COUNT ((int)(sizeof(k_univ_speeds) / sizeof(k_univ_speeds[0])))
static uint8_t s_univ_speed_idx;

static size_t s_univ_offsets[IR_UNIV_MAX_CANDS];
static size_t s_univ_cat_counts[IR_UNIV_MAX_CATS];
static uint16_t s_univ_btn_counts[8];
static TriadaList s_univ_cat_list;
static TriadaList s_univ_btn_list;
static const triada_ir_universal_category_t* s_univ_cat;
static char s_univ_title[48];
static int s_univ_btn_idx;
static void ir_univ_cycle_speed(int delta, TriadaUi* ui, uint32_t now_ms);

static uint16_t ir_univ_step_ms(void) {
    return k_univ_speeds[s_univ_speed_idx].step_ms;
}

/* "Power_on" -> "Power on" for display. */
static void ir_univ_pretty(const char* raw, char* out, size_t cap) {
    if(!out || cap == 0) return;
    size_t i = 0;
    for(; raw && raw[i] && i + 1 < cap; i++) out[i] = raw[i] == '_' ? ' ' : raw[i];
    out[i] = '\0';
}

/* Count the library entries for `name` the firmware can actually transmit
 * (supported protocol / valid RAW entry); offsets are left in s_univ_offsets. */
static size_t ir_univ_count(const char* data, size_t len, const char* name) {
    size_t n = triada_ir_lib_find(data, len, name, s_univ_offsets, IR_UNIV_MAX_CANDS);
    if(n > IR_UNIV_MAX_CANDS) n = IR_UNIV_MAX_CANDS;
    size_t ok = 0;
    for(size_t i = 0; i < n; i++) {
        triada_ir_signal_t sig;
        if(triada_ir_lib_read(data, len, s_univ_offsets[i], &sig)) {
            triada_ir_signal_free(&sig);
            ok++;
        }
    }
    return ok;
}

/* ---- category list ---- */

static TriadaScreen* ir_univ_btns_screen(void);
static TriadaScreen* ir_univ_test_screen(void);
static TriadaScreen k_ir_univ_btns;
static TriadaScreen k_ir_univ_test;

static void ir_univ_cats_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    size_t nc = triada_ir_universal_count();
    if(nc > IR_UNIV_MAX_CATS) nc = IR_UNIV_MAX_CATS;
    for(size_t i = 0; i < nc; i++) {
        const triada_ir_universal_category_t* cat = triada_ir_universal_get(i);
        const char* data = NULL;
        size_t len = 0;
        s_univ_cat_counts[i] = 0;
        if(cat && cat->button_count > 0 && triada_ir_universal_asset(cat->file, &data, &len)) {
            s_univ_cat_counts[i] = ir_univ_count(data, len, cat->buttons[0]);
        }
    }
    /* Row 0 is the send-speed setting, categories follow. */
    ui_list_init(&s_univ_cat_list, (int)nc + 1, apps_rows(ui));
    ui->dirty = true;
}

static bool ir_univ_cats_input(
    TriadaScreen* scr,
    TriadaUi* ui,
    TriadaKey key,
    TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_univ_cat_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_univ_cat_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_LEFT && ev == TRIADA_KEY_SHORT) {
        if(s_univ_cat_list.sel == 0) ir_univ_cycle_speed(-1, ui, ui_millis(ui));
        return true;
    }
    if(key == TRIADA_KEY_RIGHT && ev == TRIADA_KEY_SHORT) {
        if(s_univ_cat_list.sel == 0) ir_univ_cycle_speed(+1, ui, ui_millis(ui));
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        if(s_univ_cat_list.count <= 0) return true;
        int sel = s_univ_cat_list.sel;
        if(sel <= 0) {
            ir_univ_cycle_speed(+1, ui, ui_millis(ui));
            return true;
        }
        s_univ_cat = triada_ir_universal_get((size_t)(sel - 1));
        if(!s_univ_cat) return true;
        snprintf(s_univ_title, sizeof(s_univ_title), "%s", s_univ_cat->title);
        ui_push(ui, ir_univ_btns_screen(), +1);
        return true;
    }
    return false;
}

static void ir_univ_cats_row(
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
    if(index == 0) {
        snprintf(label, label_cap, "Speed");
        snprintf(value, value_cap, "%s", k_univ_speeds[s_univ_speed_idx].label);
        *value_color = ui->th->accent_hi;
        return;
    }
    int ci = index - 1;
    const triada_ir_universal_category_t* cat = triada_ir_universal_get((size_t)ci);
    if(!cat) {
        label[0] = '\0';
        value[0] = '\0';
        return;
    }
    snprintf(label, label_cap, "%s", cat->title);
    if(ci >= 0 && ci < IR_UNIV_MAX_CATS && s_univ_cat_counts[ci] > 0) {
        snprintf(value, value_cap, "%u sets", (unsigned)s_univ_cat_counts[ci]);
        *value_color = ui->th->accent_hi;
    } else {
        snprintf(value, value_cap, "-");
        *value_color = ui->th->dim;
    }
}

static void ir_univ_cats_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_univ_cat_list, ir_univ_cats_row, ui);
}

static const TriadaScreenOps k_ir_univ_cats_ops = {
    .name = "ir-univ-cats",
    .enter = ir_univ_cats_enter,
    .input = ir_univ_cats_input,
    .draw = ir_univ_cats_draw,
};

static TriadaScreen k_ir_univ_cats = {
    .ops = &k_ir_univ_cats_ops,
    .title = "Universal remotes",
    .hints = "UP/DW move   SEL open/cycle   hold UP back",
};

static TriadaScreen* ir_univ_cats_screen(void) {
    return &k_ir_univ_cats;
}

/* ---- buttons of one category ---- */

static void ir_univ_btns_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    int nb = 0;
    if(s_univ_cat) {
        const char* data = NULL;
        size_t len = 0;
        bool have = triada_ir_universal_asset(s_univ_cat->file, &data, &len);
        nb = (int)s_univ_cat->button_count;
        if(nb > 8) nb = 8;
        for(int i = 0; i < nb; i++) {
            s_univ_btn_counts[i] =
                have ? (uint16_t)ir_univ_count(data, len, s_univ_cat->buttons[i]) : 0;
        }
    }
    ui_list_init(&s_univ_btn_list, nb, apps_rows(ui));
    k_ir_univ_btns.title = s_univ_title;
    ui->dirty = true;
}

static bool ir_univ_btns_input(
    TriadaScreen* scr,
    TriadaUi* ui,
    TriadaKey key,
    TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_univ_btn_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_univ_btn_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        int sel = s_univ_btn_list.sel;
        if(sel < 0 || sel >= s_univ_btn_list.count || sel >= 8) return true;
        if(s_univ_btn_counts[sel] == 0) {
            triada_ui_toast(ui, "No signals for this button");
            return true;
        }
        s_univ_btn_idx = sel;
        ui_push(ui, ir_univ_test_screen(), +1);
        return true;
    }
    return false;
}

static void ir_univ_btns_row(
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
    if(!s_univ_cat || index < 0 || (size_t)index >= s_univ_cat->button_count || index >= 8) return;
    char pretty[32];
    ir_univ_pretty(s_univ_cat->buttons[index], pretty, sizeof(pretty));
    snprintf(label, label_cap, "%s", pretty);
    snprintf(value, value_cap, "%u", (unsigned)s_univ_btn_counts[index]);
    *value_color = s_univ_btn_counts[index] > 0 ? ui->th->accent_hi : ui->th->dim;
}

static void ir_univ_btns_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_univ_btn_list, ir_univ_btns_row, ui);
}

static const TriadaScreenOps k_ir_univ_btns_ops = {
    .name = "ir-univ-btns",
    .enter = ir_univ_btns_enter,
    .input = ir_univ_btns_input,
    .draw = ir_univ_btns_draw,
};

static TriadaScreen k_ir_univ_btns = {
    .ops = &k_ir_univ_btns_ops,
    .title = "",
    .hints = "UP/DW move   SEL test   hold UP back",
};

static TriadaScreen* ir_univ_btns_screen(void) {
    return &k_ir_univ_btns;
}

/* ---- brute-force test: send every library signal for the button ---- */

enum { IR_UNIV_BF_RUN = 0, IR_UNIV_BF_PAUSE, IR_UNIV_BF_DONE };

static const char* s_bf_btn_name;
static char s_bf_btn_label[32];
static char s_bf_title[48];
static char s_bf_proto[16];
static const char* s_bf_data;
static size_t s_bf_len;
static int s_bf_count;
static int s_bf_idx;
static uint8_t s_bf_state;
static bool s_bf_need_send;
static uint32_t s_bf_next_ms;

static void ir_univ_cycle_speed(int delta, TriadaUi* ui, uint32_t now_ms) {
    int n = IR_UNIV_SPEED_COUNT;
    s_univ_speed_idx = (uint8_t)(((int)s_univ_speed_idx + delta + n) % n);
    /* While running, restart the dwell timer with the new cadence. */
    if(s_bf_state == IR_UNIV_BF_RUN && s_bf_count > 0 && !s_bf_need_send) {
        s_bf_next_ms = now_ms + ir_univ_step_ms();
    }
    char msg[32];
    snprintf(msg, sizeof(msg), "Speed: %s", k_univ_speeds[s_univ_speed_idx].label);
    triada_ui_toast(ui, msg);
    ui->dirty = true;
}

static void ir_univ_bf_hints(void) {
    if(s_bf_state == IR_UNIV_BF_RUN) {
        k_ir_univ_test.hints = "SEL pause  hold SEL speed  hold UP back";
    } else if(s_bf_state == IR_UNIV_BF_PAUSE) {
        k_ir_univ_test.hints = "SEL send DW/LEFT step UP resume hold UP back";
    } else {
        k_ir_univ_test.hints = "SEL restart  hold SEL speed  hold UP back";
    }
}

static bool ir_univ_bf_send(int idx) {
    if(!s_bf_data || idx < 0 || idx >= s_bf_count) return false;
    triada_ir_signal_t sig;
    triada_ir_signal_init(&sig);
    bool ok = triada_ir_lib_read(s_bf_data, s_bf_len, s_univ_offsets[idx], &sig);
    if(ok) {
        snprintf(s_bf_proto, sizeof(s_bf_proto), "%s", sig.protocol);
        ok = triada_ir_tx_send_signal(&sig, ir_repeats(&sig));
        triada_ir_signal_free(&sig);
    }
    return ok;
}

static void ir_univ_bf_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    s_bf_count = 0;
    s_bf_idx = 0;
    s_bf_need_send = false;
    s_bf_next_ms = 0;
    s_bf_proto[0] = '\0';
    s_bf_state = IR_UNIV_BF_RUN;
    s_bf_data = NULL;
    s_bf_len = 0;
    s_bf_btn_name = NULL;
    s_bf_btn_label[0] = '\0';

    if(s_univ_cat && s_univ_btn_idx >= 0 && (size_t)s_univ_btn_idx < s_univ_cat->button_count) {
        s_bf_btn_name = s_univ_cat->buttons[s_univ_btn_idx];
        ir_univ_pretty(s_bf_btn_name, s_bf_btn_label, sizeof(s_bf_btn_label));
        snprintf(s_bf_title, sizeof(s_bf_title), "%.16s: %.24s", s_univ_cat->title, s_bf_btn_label);
        if(triada_ir_universal_asset(s_univ_cat->file, &s_bf_data, &s_bf_len)) {
            size_t n = triada_ir_lib_find(
                s_bf_data, s_bf_len, s_bf_btn_name, s_univ_offsets, IR_UNIV_MAX_CANDS);
            if(n > IR_UNIV_MAX_CANDS) n = IR_UNIV_MAX_CANDS;
            int kept = 0;
            for(size_t i = 0; i < n; i++) {
                triada_ir_signal_t sig;
                if(triada_ir_lib_read(s_bf_data, s_bf_len, s_univ_offsets[i], &sig)) {
                    triada_ir_signal_free(&sig);
                    s_univ_offsets[kept++] = s_univ_offsets[i];
                }
            }
            s_bf_count = kept;
        }
    } else {
        snprintf(s_bf_title, sizeof(s_bf_title), "Universal");
    }
    if(s_bf_count > 0) s_bf_need_send = true;
    k_ir_univ_test.title = s_bf_title;
    ir_univ_bf_hints();
    ui->dirty = true;
}

static void ir_univ_bf_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    s_bf_count = 0;
    s_bf_data = NULL;
    s_bf_len = 0;
    s_bf_need_send = false;
}

static bool ir_univ_bf_tick(TriadaScreen* scr, TriadaUi* ui, uint32_t now_ms) {
    (void)scr;
    if(s_bf_count <= 0 || s_bf_state != IR_UNIV_BF_RUN) return false;
    if(!s_bf_need_send && (int32_t)(now_ms - s_bf_next_ms) < 0) return false;
    if(s_bf_need_send) {
        s_bf_need_send = false;
    } else if(s_bf_idx + 1 < s_bf_count) {
        s_bf_idx++;
    } else {
        s_bf_state = IR_UNIV_BF_DONE;
        ir_univ_bf_hints();
        triada_ui_toast(ui, "Scan complete");
        ui->dirty = true;
        return true;
    }
    ir_univ_bf_send(s_bf_idx);
    s_bf_next_ms = now_ms + ir_univ_step_ms();
    ui->dirty = true;
    return true;
}

static bool ir_univ_bf_input(
    TriadaScreen* scr,
    TriadaUi* ui,
    TriadaKey key,
    TriadaKeyEvent ev) {
    (void)scr;
    if(s_bf_count <= 0) return false;
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_LONG) {
        /* Hold SEL cycles the sweep speed without leaving the test screen. */
        ir_univ_cycle_speed(+1, ui, ui_millis(ui));
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        if(s_bf_state == IR_UNIV_BF_RUN) {
            s_bf_state = IR_UNIV_BF_PAUSE;
        } else if(s_bf_state == IR_UNIV_BF_PAUSE) {
            bool ok = ir_univ_bf_send(s_bf_idx);
            triada_ui_toast(ui, ok ? "Sent" : "Send failed");
        } else {
            s_bf_idx = 0;
            s_bf_state = IR_UNIV_BF_RUN;
            s_bf_need_send = true;
        }
        ir_univ_bf_hints();
        ui->dirty = true;
        return true;
    }
    if(s_bf_state == IR_UNIV_BF_RUN) return false;
    if(key == TRIADA_KEY_UP && ev == TRIADA_KEY_SHORT) {
        if(s_bf_state == IR_UNIV_BF_DONE) {
            s_bf_state = IR_UNIV_BF_PAUSE;
        } else {
            s_bf_state = IR_UNIV_BF_RUN;
            s_bf_idx = (s_bf_idx + 1 < s_bf_count) ? (s_bf_idx + 1) : 0;
            s_bf_need_send = true;
        }
        ir_univ_bf_hints();
        ui->dirty = true;
        return true;
    }
    if((key == TRIADA_KEY_DOWN || key == TRIADA_KEY_RIGHT || key == TRIADA_KEY_LEFT) &&
       (ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT)) {
        if(s_bf_state == IR_UNIV_BF_DONE) s_bf_state = IR_UNIV_BF_PAUSE;
        int step = (key == TRIADA_KEY_LEFT) ? -1 : +1;
        s_bf_idx = (s_bf_idx + step + s_bf_count) % s_bf_count;
        ir_univ_bf_send(s_bf_idx);
        ir_univ_bf_hints();
        ui->dirty = true;
        return true;
    }
    return false;
}

static void ir_univ_bf_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int x = 10, y = r.y + 6, w = TRIADA_SCREEN_W - 20, h = r.h - 12;
    gfx_fill_round_rect(c, x, y, w, h, th->radius, th->surface);
    gfx_round_frame(c, x, y, w, h, th->radius, th->border);
    if(s_bf_count <= 0) {
        const char* msg = "No signals for this button";
        gfx_text(c, (TRIADA_SCREEN_W - gfx_text_width(msg, th->font_text)) / 2, y + h / 2 - 8,
                 msg, th->font_text, th->red);
        return;
    }
    const char* badge = s_bf_state == IR_UNIV_BF_RUN     ? "SCANNING"
                        : s_bf_state == IR_UNIV_BF_PAUSE ? "PAUSED"
                                                         : "DONE";
    uint16_t bcol = s_bf_state == IR_UNIV_BF_RUN     ? th->green
                    : s_bf_state == IR_UNIV_BF_PAUSE ? th->yellow
                                                     : th->dim;
    gfx_text(c, x + 12, y + 8, s_bf_btn_label, th->font_title, th->accent_hi);
    gfx_text(c, x + w - 12 - gfx_text_width(badge, th->font_text), y + 10, badge, th->font_text,
             bcol);
    gfx_hline(c, x + 12, y + 30, w - 24, th->border);

    char cnt[32];
    snprintf(cnt, sizeof(cnt), "%d / %d", s_bf_idx + 1, s_bf_count);
    gfx_text(c, x + 12, y + 38, cnt, th->font_title, th->text);
    if(s_bf_proto[0]) {
        char pr[32];
        snprintf(pr, sizeof(pr), "Signal: %s", s_bf_proto);
        gfx_text(c, x + 12, y + 60, pr, th->font_text, th->dim);
    }
    const char* spd = k_univ_speeds[s_univ_speed_idx].label;
    gfx_text(c, x + w - 12 - gfx_text_width(spd, th->font_text), y + 60, spd, th->font_text,
             th->accent_hi);
    const int py = y + h - 22;
    const int sw = w - 24;
    gfx_fill_round_rect(c, x + 12, py, sw, 8, 3, th->border);
    int pw = sw * (s_bf_idx + 1) / s_bf_count;
    if(pw > 2) gfx_fill_round_rect(c, x + 12, py, pw, 8, 3, th->accent);
    const char* st = s_bf_state == IR_UNIV_BF_RUN ? "testing - stop when the device reacts"
                     : s_bf_state == IR_UNIV_BF_PAUSE
                         ? "SEL resend  DW next  LEFT prev  UP resume"
                         : "finished - SEL to restart";
    gfx_text(c, x + 12, py - 16, st, th->font_text, th->muted);
}

static const TriadaScreenOps k_ir_univ_test_ops = {
    .name = "ir-univ-test",
    .enter = ir_univ_bf_enter,
    .exit = ir_univ_bf_exit,
    .input = ir_univ_bf_input,
    .draw = ir_univ_bf_draw,
    .tick = ir_univ_bf_tick,
};

static TriadaScreen k_ir_univ_test = {
    .ops = &k_ir_univ_test_ops,
    .title = "",
    .hints = "SEL pause   hold UP back",
};

static TriadaScreen* ir_univ_test_screen(void) {
    return &k_ir_univ_test;
}

/* ------------------------------------------------------------------------- */
/* IR jammer                                                                 */
/* ------------------------------------------------------------------------- */

enum { IRJ_ITEM_CARRIER = 0, IRJ_ITEM_MODE, IRJ_ITEM_RUN, IRJ_ITEM_COUNT };

static TriadaList s_jam_list;
static uint8_t s_jam_khz_idx = 1; /* 36 / 38 / 40 kHz */
static bool s_jam_modulated = true;
static bool s_jam_on;

static uint32_t ir_jam_freq(void) {
    static const uint32_t k_hz[3] = {36000, 38000, 40000};
    return k_hz[s_jam_khz_idx % 3];
}

static void ir_jammer_enter(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    s_jam_on = false;
    ui_list_init(&s_jam_list, IRJ_ITEM_COUNT, apps_rows(ui));
}

static void ir_jammer_exit(TriadaScreen* scr, TriadaUi* ui) {
    (void)scr;
    (void)ui;
    if(s_jam_on) {
        triada_ir_jammer_stop();
        s_jam_on = false;
    }
}

static void ir_jam_cycle(int delta) {
    int sel = s_jam_list.sel;
    if(sel == IRJ_ITEM_CARRIER) {
        int i = ((int)s_jam_khz_idx + delta + 3) % 3;
        s_jam_khz_idx = (uint8_t)i;
    } else if(sel == IRJ_ITEM_MODE) {
        s_jam_modulated = !s_jam_modulated;
    }
}

static bool ir_jammer_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_jam_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_jam_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_LEFT && ev == TRIADA_KEY_SHORT) {
        if(s_jam_on) triada_ui_toast(ui, "Stop jammer first");
        else {
            ir_jam_cycle(-1);
            ui->dirty = true;
        }
        return true;
    }
    if(key == TRIADA_KEY_RIGHT && ev == TRIADA_KEY_SHORT) {
        if(s_jam_on) triada_ui_toast(ui, "Stop jammer first");
        else {
            ir_jam_cycle(+1);
            ui->dirty = true;
        }
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        int sel = s_jam_list.sel;
        if(sel == IRJ_ITEM_RUN) {
            if(s_jam_on) {
                triada_ir_jammer_stop();
                s_jam_on = false;
                triada_ui_toast(ui, "IR jammer stopped");
            } else if(triada_ir_jammer_start(ir_jam_freq(), s_jam_modulated)) {
                s_jam_on = true;
                triada_ui_toast(ui, "IR jammer running");
            } else {
                triada_ui_toast(ui, "IR jammer start failed");
            }
            ui->dirty = true;
        } else if(s_jam_on) {
            triada_ui_toast(ui, "Stop jammer first");
        } else {
            ir_jam_cycle(+1);
            ui->dirty = true;
        }
        return true;
    }
    return false;
}

static void ir_jammer_row(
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
    case IRJ_ITEM_CARRIER:
        snprintf(label, label_cap, "Carrier");
        snprintf(value, value_cap, "%lu kHz", (unsigned long)(ir_jam_freq() / 1000u));
        break;
    case IRJ_ITEM_MODE:
        snprintf(label, label_cap, "Mode");
        snprintf(value, value_cap, "%s", s_jam_modulated ? "modulated" : "continuous");
        break;
    case IRJ_ITEM_RUN:
        snprintf(label, label_cap, "IR jammer");
        if(s_jam_on) {
            snprintf(value, value_cap, "STOP");
            *value_color = ui->th->red;
        } else {
            snprintf(value, value_cap, "START");
            *value_color = ui->th->green;
        }
        break;
    default:
        label[0] = '\0';
        break;
    }
}

static void ir_jammer_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    TriadaRect r = ui_content_rect(ui);
    r.y += 4;
    r.h -= 4;
    ui_list_draw(c, ui->th, r, &s_jam_list, ir_jammer_row, ui);
}

static const TriadaScreenOps k_ir_jammer_ops = {
    .name = "ir-jammer",
    .enter = ir_jammer_enter,
    .exit = ir_jammer_exit,
    .input = ir_jammer_input,
    .draw = ir_jammer_draw,
};

static TriadaScreen k_ir_jammer = {
    .ops = &k_ir_jammer_ops,
    .title = "IR jammer",
    .hints = "SEL change/run   LEFT/RIGHT +/-   hold UP back",
};

static TriadaScreen* ir_jammer_screen(void) {
    return &k_ir_jammer;
}

/* ------------------------------------------------------------------------- */
/* Factory                                                                   */
/* ------------------------------------------------------------------------- */

TriadaScreen* app_ir_screen(void) {
    return &k_ir_menu;
}
