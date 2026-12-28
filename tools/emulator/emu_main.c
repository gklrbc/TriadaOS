/* TriadaOS UI emulator (Win32, no external dependencies).
 *
 * Build (MSVC):  see build.bat
 * Run window:    triadaos_emu.exe
 * Keys:          W/Up = UP, S/Down = DW, A/Left = LEFT, D/Right = RIGHT,
 *                Enter/Space = SEL, Esc/Backspace = Back,
 *                L = SEL long, R = DW repeat
 * Screenshot:    triadaos_emu.exe --shot out.bmp --keys "ok wait200 down wait80 ok wait300"
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

#include "triada_gfx.h"
#include "triada_ui.h"
#include "triada_ui_internal.h"

#define EMU_W TRIADA_SCREEN_W
#define EMU_H TRIADA_SCREEN_H
#define EMU_SCALE 3

static uint32_t g_emu_time_ms = 0;
static const char* g_emu_theme = NULL;
static uint16_t* g_emu_wall = NULL;
static bool g_kbd_demo = false;

static void emu_kb_done(TriadaUi* ui, const char* text, void* ctx) {
    (void)ui;
    (void)ctx;
    printf("[emu] keyboard result: \"%s\"\n", text);
}

static const uint16_t* emu_get_wallpaper(void* ctx) {
    (void)ctx;
    return g_emu_wall;
}

/* Load a 320x170 RGB565 raw wallpaper and pre-dim it like the device does. */
static bool emu_load_wall(const char* path) {
    FILE* f = fopen(path, "rb");
    if(!f) return false;
    size_t n = (size_t)EMU_W * EMU_H;
    uint16_t* buf = (uint16_t*)malloc(n * sizeof(uint16_t));
    if(!buf) {
        fclose(f);
        return false;
    }
    size_t got = fread(buf, sizeof(uint16_t), n, f);
    fclose(f);
    if(got != n) {
        free(buf);
        return false;
    }
    for(size_t i = 0; i < n; i++) buf[i] = gfx_mix(TRIADA_COLOR_BG, buf[i], 150);
    free(g_emu_wall);
    g_emu_wall = buf;
    return true;
}

/* ------------------------------------------------------------------------- */
/* Emulator platform                                                         */
/* ------------------------------------------------------------------------- */

static uint32_t emu_millis(void* ctx) {
    (void)ctx;
    return g_emu_time_ms;
}

static void* emu_fb_alloc(void* ctx, size_t bytes) {
    (void)ctx;
    return malloc(bytes);
}

static void emu_fb_free(void* ctx, void* ptr) {
    (void)ctx;
    free(ptr);
}

static bool emu_get_datetime(void* ctx, TriadaDateTime* dt) {
    (void)ctx;
    time_t t = time(NULL);
    struct tm* tm = localtime(&t);
    if(!tm) return false;
    dt->year = tm->tm_year + 1900;
    dt->mon = tm->tm_mon + 1;
    dt->day = tm->tm_mday;
    dt->hour = tm->tm_hour;
    dt->min = tm->tm_min;
    dt->sec = tm->tm_sec;
    dt->wday = tm->tm_wday;
    dt->valid = true;
    return true;
}

static int g_emu_batt_pct = 82;

static bool emu_get_battery(void* ctx, int* percent, float* volts, bool* charging) {
    (void)ctx;
    *percent = g_emu_batt_pct;
    *volts = 3.92f;
    *charging = false;
    return true;
}

static bool emu_get_sd_info(void* ctx, TriadaSdInfo* info) {
    (void)ctx;
    info->present = true;
    info->total_mb = 29664;
    info->free_mb = 21480;
    return true;
}

static void emu_get_mem(void* ctx, uint32_t* heap_free, uint32_t* heap_largest, uint32_t* psram_free) {
    (void)ctx;
    *heap_free = 212 * 1024;
    *heap_largest = 110 * 1024;
    *psram_free = 7 * 1024 * 1024 + 900 * 1024;
}

static const char* emu_get_version(void* ctx) {
    (void)ctx;
    return "v0.1.0-dev";
}

static void emu_self_test(void* ctx, char* out, size_t cap) {
    (void)ctx;
    snprintf(
        out,
        cap,
        "[OK] Display i80 320x170\n"
        "[OK] Buttons UP/DW/SEL\n"
        "[OK] Battery ADC 3.92V 82%%\n"
        "[OK] SD card 29.0 GB\n"
        "[OK] CC1101 version 0x14\n"
        "[OK] nRF24 probe CH 0x55/0x2A\n"
        "[OK] IR loopback (emulated)\n"
        "[OK] Heap 212K / PSRAM 7.9M\n"
        "Done: 8 passed, 0 failed");
}

static void emu_settings_changed(void* ctx, const TriadaSettings* s) {
    (void)ctx;
    printf(
        "[emu] settings: brightness=%u dim=%us sleep=%us rows=%u theme=%s log=%u\n",
        (unsigned)s->brightness,
        (unsigned)s->dim_sec,
        (unsigned)s->sleep_sec,
        (unsigned)s->list_rows,
        s->theme,
        (unsigned)s->log_level);
}

static void emu_factory_reset(void* ctx) {
    (void)ctx;
    g_emu_batt_pct = 82;
    printf("[emu] factory reset\n");
}

/* ------------------------------------------------------------------------- */
/* BMP writer (screenshot mode)                                              */
/* ------------------------------------------------------------------------- */

static bool write_bmp(const char* path, const uint16_t* fb, int w, int h) {
    FILE* f = fopen(path, "wb");
    if(!f) return false;
    int row_size = (w * 3 + 3) & ~3;
    int data_size = row_size * h;
    uint8_t hdr[54] = {0};
    hdr[0] = 'B';
    hdr[1] = 'M';
    uint32_t total = 54u + (uint32_t)data_size;
    memcpy(&hdr[2], &total, 4);
    uint32_t off = 54;
    memcpy(&hdr[10], &off, 4);
    uint32_t info = 40;
    memcpy(&hdr[14], &info, 4);
    int32_t ww = w, hh = h;
    memcpy(&hdr[18], &ww, 4);
    memcpy(&hdr[22], &hh, 4);
    uint16_t planes = 1, bpp = 24;
    memcpy(&hdr[26], &planes, 2);
    memcpy(&hdr[28], &bpp, 2);
    memcpy(&hdr[34], &data_size, 4);
    fwrite(hdr, 1, 54, f);
    uint8_t* row = (uint8_t*)malloc((size_t)row_size);
    for(int y = h - 1; y >= 0; y--) {
        memset(row, 0, (size_t)row_size);
        for(int x = 0; x < w; x++) {
            uint16_t px = fb[y * w + x];
            uint8_t r = (uint8_t)(((px >> 11) & 0x1F) * 255 / 31);
            uint8_t g = (uint8_t)(((px >> 5) & 0x3F) * 255 / 63);
            uint8_t b = (uint8_t)((px & 0x1F) * 255 / 31);
            row[x * 3 + 0] = b;
            row[x * 3 + 1] = g;
            row[x * 3 + 2] = r;
        }
        fwrite(row, 1, (size_t)row_size, f);
    }
    free(row);
    fclose(f);
    return true;
}

/* ------------------------------------------------------------------------- */
/* Shared setup                                                              */
/* ------------------------------------------------------------------------- */

static TriadaUi* create_ui(void) {
    TriadaUiPlatform p;
    memset(&p, 0, sizeof(p));
    p.millis = emu_millis;
    p.fb_alloc = emu_fb_alloc;
    p.fb_free = emu_fb_free;
    p.get_datetime = emu_get_datetime;
    p.get_battery = emu_get_battery;
    p.get_sd_info = emu_get_sd_info;
    p.get_mem = emu_get_mem;
    p.get_version = emu_get_version;
    p.self_test = emu_self_test;
    p.settings_changed = emu_settings_changed;
    p.factory_reset = emu_factory_reset;
    p.get_wallpaper = emu_get_wallpaper;
    TriadaSettings s;
    memset(&s, 0, sizeof(s));
    s.brightness = 80;
    s.dim_sec = 180;
    s.sleep_sec = 300;
    s.list_rows = 7;
    s.log_level = 3;
    snprintf(s.theme, sizeof(s.theme), "%s", g_emu_theme ? g_emu_theme : "dark-blue");
    return triada_ui_create(&p, &s);
}

static void send_key(TriadaUi* ui, const char* name) {
    if(strcmp(name, "up") == 0) triada_ui_input(ui, TRIADA_KEY_UP, TRIADA_KEY_SHORT);
    else if(strcmp(name, "down") == 0) triada_ui_input(ui, TRIADA_KEY_DOWN, TRIADA_KEY_SHORT);
    else if(strcmp(name, "downrep") == 0) triada_ui_input(ui, TRIADA_KEY_DOWN, TRIADA_KEY_REPEAT);
    else if(strcmp(name, "left") == 0) triada_ui_input(ui, TRIADA_KEY_LEFT, TRIADA_KEY_SHORT);
    else if(strcmp(name, "right") == 0) triada_ui_input(ui, TRIADA_KEY_RIGHT, TRIADA_KEY_SHORT);
    else if(strcmp(name, "ok") == 0) triada_ui_input(ui, TRIADA_KEY_OK, TRIADA_KEY_SHORT);
    else if(strcmp(name, "oklong") == 0) triada_ui_input(ui, TRIADA_KEY_OK, TRIADA_KEY_LONG);
    else if(strcmp(name, "back") == 0) triada_ui_input(ui, TRIADA_KEY_BACK, TRIADA_KEY_SHORT);
}

static void advance(TriadaUi* ui, uint32_t ms) {
    uint32_t end = g_emu_time_ms + ms;
    while(g_emu_time_ms < end) {
        g_emu_time_ms += 20;
        triada_ui_tick(ui);
    }
}

/* ------------------------------------------------------------------------- */
/* Screenshot mode                                                           */
/* ------------------------------------------------------------------------- */

static int run_shot(const char* out_path, const char* keys) {
    TriadaUi* ui = create_ui();
    if(!ui) return 1;
    if(g_kbd_demo) {
        ui_text_input(ui, "WiFi network (SSID)", "", false, 32, emu_kb_done, NULL);
        advance(ui, 260);
    }
    advance(ui, 120);
    if(keys) {
        char buf[1024];
        strncpy(buf, keys, sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = '\0';
        char* tok = strtok(buf, " ");
        while(tok) {
            if(strncmp(tok, "wait", 4) == 0) {
                int ms = atoi(tok + 4);
                if(ms > 0) advance(ui, (uint32_t)ms);
            } else {
                send_key(ui, tok);
                advance(ui, 20);
            }
            tok = strtok(NULL, " ");
        }
    }
    /* let any transition finish */
    advance(ui, 260);
    bool ok = write_bmp(out_path, triada_ui_framebuffer(ui), EMU_W, EMU_H);
    printf("[emu] wrote %s: %s\n", out_path, ok ? "ok" : "FAILED");
    triada_ui_destroy(ui);
    return ok ? 0 : 1;
}

/* ------------------------------------------------------------------------- */
/* Window mode                                                               */
/* ------------------------------------------------------------------------- */

static TriadaUi* g_ui = NULL;
static uint32_t g_start_ms = 0;
static uint32_t g_last_key_ms = 0;
static const char* g_pending_key = NULL;

static void present(HDC hdc, const uint16_t* fb) {
    static uint32_t pixels[EMU_W * EMU_H];
    for(int i = 0; i < EMU_W * EMU_H; i++) {
        uint16_t px = fb[i];
        uint32_t r = ((px >> 11) & 0x1F) * 255 / 31;
        uint32_t g = ((px >> 5) & 0x3F) * 255 / 63;
        uint32_t b = (px & 0x1F) * 255 / 31;
        pixels[i] = (r << 16) | (g << 8) | b;
    }
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = EMU_W;
    bmi.bmiHeader.biHeight = -EMU_H; /* top-down */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    StretchDIBits(
        hdc,
        0,
        0,
        EMU_W * EMU_SCALE,
        EMU_H * EMU_SCALE,
        0,
        0,
        EMU_W,
        EMU_H,
        pixels,
        &bmi,
        DIB_RGB_COLORS,
        SRCCOPY);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch(msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if(g_ui) present(hdc, triada_ui_framebuffer(g_ui));
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_KEYDOWN:
        switch(wp) {
        case VK_UP:
        case 'W':
            g_pending_key = "up";
            break;
        case VK_DOWN:
        case 'S':
            g_pending_key = "down";
            break;
        case VK_LEFT:
        case 'A':
            g_pending_key = "left";
            break;
        case VK_RIGHT:
        case 'D':
            g_pending_key = "right";
            break;
        case VK_RETURN:
        case VK_SPACE:
            g_pending_key = "ok";
            break;
        case VK_ESCAPE:
        case VK_BACK:
            g_pending_key = "back";
            break;
        case 'L':
            g_pending_key = "oklong";
            break;
        case 'R':
            g_pending_key = "downrep";
            break;
        default:
            break;
        }
        if(g_pending_key) g_last_key_ms = g_emu_time_ms;
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
}

static int run_window(void) {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = "TriadaOSEmu";
    RegisterClassA(&wc);

    RECT rc = {0, 0, EMU_W * EMU_SCALE, EMU_H * EMU_SCALE};
    AdjustWindowRect(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    HWND hwnd = CreateWindowExA(
        0,
        "TriadaOSEmu",
        "TriadaOS emulator 320x170 (x3) — W/S/A/D, Enter=SEL, Esc=Back, L=SEL long, R=repeat",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        rc.right - rc.left,
        rc.bottom - rc.top,
        NULL,
        NULL,
        wc.hInstance,
        NULL);
    if(!hwnd) return 1;
    ShowWindow(hwnd, SW_SHOW);

    g_ui = create_ui();
    if(!g_ui) return 1;
    g_start_ms = GetTickCount();
    g_emu_time_ms = 0;

    MSG msg;
    bool running = true;
    while(running) {
        while(PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            if(msg.message == WM_QUIT) running = false;
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        g_emu_time_ms = GetTickCount() - g_start_ms;
        if(g_pending_key) {
            send_key(g_ui, g_pending_key);
            g_pending_key = NULL;
        }
        if(triada_ui_tick(g_ui)) {
            InvalidateRect(hwnd, NULL, FALSE);
            UpdateWindow(hwnd);
        }
        Sleep(8);
    }
    triada_ui_destroy(g_ui);
    return 0;
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(65001);
    const char* shot = NULL;
    const char* keys = NULL;
    const char* wall = NULL;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "--shot") == 0 && i + 1 < argc) shot = argv[++i];
        else if(strcmp(argv[i], "--keys") == 0 && i + 1 < argc) keys = argv[++i];
        else if(strcmp(argv[i], "--theme") == 0 && i + 1 < argc) g_emu_theme = argv[++i];
        else if(strcmp(argv[i], "--wall") == 0 && i + 1 < argc) wall = argv[++i];
        else if(strcmp(argv[i], "--kbd") == 0) g_kbd_demo = true;
    }
    if(wall && !emu_load_wall(wall)) printf("[emu] cannot load wallpaper: %s\n", wall);
    if(shot) return run_shot(shot, keys);
    return run_window();
}
