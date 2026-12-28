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
            char msg[48];
            if(fe->size >= 1024u * 1024u)
                snprintf(msg, sizeof(msg), "%s  %lu.%lu MB", fe->name, (unsigned long)(fe->size / (1024u * 1024u)),
                         (unsigned long)((fe->size % (1024u * 1024u)) * 10u / (1024u * 1024u)));
            else if(fe->size >= 1024u)
                snprintf(msg, sizeof(msg), "%s  %lu KB", fe->name, (unsigned long)(fe->size / 1024u));
            else
                snprintf(msg, sizeof(msg), "%s  %lu B", fe->name, (unsigned long)fe->size);
            triada_ui_toast(ui, msg);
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
