/* Files app: simple SD card browser (/sdcard). SEL opens a directory (or
 * reports a file size), LEFT goes to the parent directory, hold UP backs out
 * of the app. */

#include "apps_internal.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "triada_board.h"

#define FILES_MAX_ENTRIES 96
#define FILES_PATH_CAP 128

typedef struct {
    char name[64];
    bool dir;
    uint32_t size;
} FileEntry;

static FileEntry s_entries[FILES_MAX_ENTRIES];
static int s_count;
static TriadaList s_list;
static char s_path[FILES_PATH_CAP] = TRIADA_SD_MOUNT;
static char s_title[FILES_PATH_CAP + 8];
static char s_note[64];

/* ---- file preview (text or hex dump of the first 1 KB) ---- */

#define FILE_PREV_BYTES 1024
static char s_prev_name[68];
static char s_prev_buf[FILE_PREV_BYTES + 1];
static int s_prev_len;
static bool s_prev_hex;
static int s_prev_scroll;
static int s_prev_lines;

static TriadaScreen* files_preview_screen(void);

static bool files_show_preview(TriadaUi* ui, const FileEntry* fe) {
    char full[256];
    snprintf(full, sizeof(full), "%.127s/%.100s", s_path, fe->name);
    FILE* f = fopen(full, "rb");
    if(!f) {
        triada_ui_toast(ui, "Cannot open file");
        return false;
    }
    s_prev_len = (int)fread(s_prev_buf, 1, FILE_PREV_BYTES, f);
    fclose(f);
    s_prev_buf[s_prev_len] = '\0';
    int printable = 0;
    for(int i = 0; i < s_prev_len; i++) {
        unsigned char ch = (unsigned char)s_prev_buf[i];
        if(ch == '\n' || ch == '\r' || ch == '\t' || (ch >= 32 && ch < 127)) printable++;
    }
    s_prev_hex = !(s_prev_len > 0 && printable * 10 >= s_prev_len * 8);
    s_prev_scroll = 0;
    if(s_prev_hex) {
        s_prev_lines = (s_prev_len + 9) / 10;
    } else {
        int lines = 1;
        for(int i = 0; i < s_prev_len; i++) {
            if(s_prev_buf[i] == '\n') lines++;
        }
        s_prev_lines = lines;
    }
    snprintf(s_prev_name, sizeof(s_prev_name), "%.60s", fe->name);
    ui_push(ui, files_preview_screen(), +1);
    return true;
}

static int files_cmp(const void* a, const void* b) {
    const FileEntry* fa = (const FileEntry*)a;
    const FileEntry* fb = (const FileEntry*)b;
    if(fa->dir != fb->dir) return fa->dir ? -1 : 1;
    return strcasecmp(fa->name, fb->name);
}

static void files_reload(TriadaUi* ui) {
    s_count = 0;
    s_note[0] = '\0';
    snprintf(s_title, sizeof(s_title), "%s", s_path);

    if(!triada_board_sd_present()) {
        snprintf(s_note, sizeof(s_note), "No SD card");
        ui_list_init(&s_list, 0, apps_rows(ui));
        if(ui) ui->dirty = true;
        return;
    }

    DIR* d = opendir(s_path);
    if(!d) {
        snprintf(s_note, sizeof(s_note), "Cannot open folder");
        ui_list_init(&s_list, 0, apps_rows(ui));
        if(ui) ui->dirty = true;
        return;
    }
    struct dirent* e;
    while((e = readdir(d)) != NULL && s_count < FILES_MAX_ENTRIES) {
        if(strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        FileEntry* fe = &s_entries[s_count];
        snprintf(fe->name, sizeof(fe->name), "%.63s", e->d_name);
        char full[256];
        snprintf(full, sizeof(full), "%.127s/%.100s", s_path, e->d_name);
        struct stat st;
        if(stat(full, &st) == 0) {
            fe->dir = S_ISDIR(st.st_mode);
            fe->size = (uint32_t)st.st_size;
        } else {
            fe->dir = false;
            fe->size = 0;
        }
        s_count++;
    }
    closedir(d);
    if(s_count > 1) qsort(s_entries, (size_t)s_count, sizeof(FileEntry), files_cmp);
    ui_list_init(&s_list, s_count, apps_rows(ui));
    if(ui) ui->dirty = true;
}

static void files_enter(TriadaScreen* scr, TriadaUi* ui) {
    snprintf(s_path, sizeof(s_path), "%s", TRIADA_SD_MOUNT);
    scr->title = s_title;
    files_reload(ui);
}

static bool files_go_up(TriadaUi* ui) {
    if(strcmp(s_path, TRIADA_SD_MOUNT) == 0) return false;
    char* slash = strrchr(s_path, '/');
    if(!slash || slash <= s_path + strlen(TRIADA_SD_MOUNT) - 1) {
        snprintf(s_path, sizeof(s_path), "%s", TRIADA_SD_MOUNT);
    } else {
        *slash = '\0';
    }
    files_reload(ui);
    return true;
}

static bool files_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(ui_list_move(&s_list, -1, false)) ui->dirty = true;
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        if(ui_list_move(&s_list, +1, false)) ui->dirty = true;
        return true;
    }
    if(key == TRIADA_KEY_LEFT && ev == TRIADA_KEY_SHORT) {
        files_go_up(ui);
        return true;
    }
    if(key == TRIADA_KEY_OK && ev == TRIADA_KEY_SHORT) {
        if(s_count == 0) return true;
        const FileEntry* fe = &s_entries[s_list.sel];
        if(fe->dir) {
            size_t len = strlen(s_path);
            if(len + 1 + strlen(fe->name) < sizeof(s_path)) {
                snprintf(s_path + len, sizeof(s_path) - len, "/%.63s", fe->name);
                files_reload(ui);
            }
        } else {
            files_show_preview(ui, fe);
        }
        return true;
    }
    return false;
}

static void files_row(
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
    if(index < 0 || index >= s_count) return;
    const FileEntry* fe = &s_entries[index];
    if(fe->dir) {
        snprintf(label, label_cap, "%s/", fe->name);
        value[0] = '\0';
        *value_color = ui->th->accent_hi;
    } else {
        snprintf(label, label_cap, "%s", fe->name);
        if(fe->size >= 1024u * 1024u)
            snprintf(value, value_cap, "%lu.%luM", (unsigned long)(fe->size / (1024u * 1024u)),
                     (unsigned long)((fe->size % (1024u * 1024u)) * 10u / (1024u * 1024u)));
        else if(fe->size >= 1024u)
            snprintf(value, value_cap, "%luK", (unsigned long)(fe->size / 1024u));
        else
            snprintf(value, value_cap, "%luB", (unsigned long)fe->size);
        *value_color = ui->th->dim;
    }
}

static void files_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int y0 = r.y + 3;
    char head[140];
    snprintf(head, sizeof(head), "SD:%s", s_path + strlen(TRIADA_SD_MOUNT));
    gfx_text_clip(c, 8, y0, TRIADA_SCREEN_W - 16, head, th->font_text, th->accent_hi);
    if(s_count == 0) {
        int nw = gfx_text_width(s_note, th->font_text);
        gfx_text(c, (TRIADA_SCREEN_W - nw) / 2, r.y + r.h / 2 - 4, s_note, th->font_text, th->dim);
        return;
    }
    TriadaRect lr = r;
    lr.y += 18;
    lr.h -= 18;
    ui_list_draw(c, th, lr, &s_list, files_row, ui);
}

static const TriadaScreenOps k_files_ops = {
    .name = "files",
    .enter = files_enter,
    .input = files_input,
    .draw = files_draw,
};

static TriadaScreen k_files = {
    .ops = &k_files_ops,
    .title = "Files",
    .hints = "SEL open   LEFT up   hold UP back",
};

TriadaScreen* app_files_screen(void) {
    return &k_files;
}

/* ---- preview screen ---- */

static bool files_prev_input(TriadaScreen* scr, TriadaUi* ui, TriadaKey key, TriadaKeyEvent ev) {
    (void)scr;
    const int visible = 7;
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_UP) {
        if(s_prev_scroll > 0) {
            s_prev_scroll--;
            ui->dirty = true;
        }
        return true;
    }
    if((ev == TRIADA_KEY_SHORT || ev == TRIADA_KEY_REPEAT) && key == TRIADA_KEY_DOWN) {
        int max_scroll = s_prev_lines > visible ? s_prev_lines - visible : 0;
        if(s_prev_scroll < max_scroll) {
            s_prev_scroll++;
            ui->dirty = true;
        }
        return true;
    }
    return false;
}

static void files_prev_draw(TriadaScreen* scr, TriadaUi* ui, TriadaCanvas* c) {
    (void)scr;
    const TriadaTheme* th = ui->th;
    TriadaRect r = ui_content_rect(ui);
    const int x = 4, y = r.y + 2, w = TRIADA_SCREEN_W - 8, h = r.h - 4;
    gfx_fill_round_rect(c, x, y, w, h, th->radius, th->surface);
    gfx_round_frame(c, x, y, w, h, th->radius, th->border);

    const int line_h = 16;
    const int tx = x + 8;
    int ty = y + 6;

    if(s_prev_len == 0) {
        gfx_text(c, tx, ty + 30, "Empty file", th->font_text, th->dim);
        return;
    }

    if(s_prev_hex) {
        for(int line = s_prev_scroll; line < s_prev_lines && line < s_prev_scroll + 7; line++) {
            char buf[48];
            int off = line * 10;
            int n = snprintf(buf, sizeof(buf), "%04X  ", (unsigned)off);
            for(int i = 0; i < 10 && off + i < s_prev_len; i++) {
                n += snprintf(buf + n, sizeof(buf) - (size_t)n, "%02X ",
                              (unsigned char)s_prev_buf[off + i]);
            }
            gfx_text(c, tx, ty, buf, th->font_text, th->text);
            ty += line_h;
        }
        return;
    }

    /* text mode: skip s_prev_scroll lines, then draw up to 7 clipped lines */
    int line = 0;
    int pos = 0;
    while(pos < s_prev_len && line < s_prev_scroll) {
        if(s_prev_buf[pos] == '\n') line++;
        pos++;
    }
    while(pos < s_prev_len && line < s_prev_scroll + 7) {
        int end = pos;
        while(end < s_prev_len && s_prev_buf[end] != '\n') end++;
        int len = end - pos;
        if(len > 0 && s_prev_buf[pos + len - 1] == '\r') len--;
        char buf[64];
        if(len > 37) len = 37;
        if(len < 0) len = 0;
        memcpy(buf, s_prev_buf + pos, (size_t)len);
        buf[len] = '\0';
        gfx_text(c, tx, ty, buf, th->font_text, th->text);
        ty += line_h;
        pos = end + 1;
        line++;
    }
}

static const TriadaScreenOps k_files_prev_ops = {
    .name = "files-preview",
    .input = files_prev_input,
    .draw = files_prev_draw,
};

static TriadaScreen k_files_prev = {
    .ops = &k_files_prev_ops,
    .title = "",
    .hints = "UP/DW scroll   hold UP back",
};

static TriadaScreen* files_preview_screen(void) {
    k_files_prev.title = s_prev_name;
    return &k_files_prev;
}
