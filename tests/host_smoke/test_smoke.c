/* TriadaOS host interaction smoke / fuzz test.
 *
 * Links the real UI + app screens against stubbed backends (stubs.c) and
 * drives scripted tours + random key presses through every screen. Built with
 * MSVC /fsanitize=address when available so memory errors abort the run. */
#include <direct.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "triada_apps.h"
#include "triada_ui.h"

int host_mkdir(const char* path) {
    return _mkdir(path);
}

extern uint32_t host_stub_millis;

static TriadaUi* g_ui;
static uint32_t g_rng = 0x1234567u;
static int g_steps;

static uint32_t rnd(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

/* ---- platform hooks ---- */
static uint32_t hook_millis(void* ctx) {
    (void)ctx;
    return host_stub_millis;
}
static void* hook_fb_alloc(void* ctx, size_t bytes) {
    (void)ctx;
    return malloc(bytes);
}
static void hook_fb_free(void* ctx, void* p) {
    (void)ctx;
    free(p);
}
static bool hook_datetime(void* ctx, TriadaDateTime* dt) {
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
static bool hook_battery(void* ctx, int* pct, float* volts, bool* ch) {
    (void)ctx;
    *pct = 82;
    *volts = 3.92f;
    *ch = false;
    return true;
}
static bool hook_sd(void* ctx, TriadaSdInfo* info) {
    (void)ctx;
    info->present = true;
    info->total_mb = 29664;
    info->free_mb = 21480;
    return true;
}
static void hook_mem(void* ctx, uint32_t* hf, uint32_t* hl, uint32_t* pf) {
    (void)ctx;
    *hf = 200 * 1024;
    *hl = 100 * 1024;
    *pf = 7 * 1024 * 1024;
}
static const char* hook_version(void* ctx) {
    (void)ctx;
    return "v0.2.0-test";
}
static void hook_selftest(void* ctx, char* out, size_t cap) {
    (void)ctx;
    snprintf(out, cap, "Display  OK  test\nButtons  OK  test\nCC1101   OK  version 0x14\nSD card  OK\nBattery  OK\n");
}
static void hook_settings(void* ctx, const TriadaSettings* s) {
    (void)ctx;
    (void)s;
}
static void hook_factory_reset(void* ctx) {
    (void)ctx;
}
static const uint16_t* hook_wallpaper(void* ctx) {
    (void)ctx;
    return NULL;
}

static void advance(uint32_t ms) {
    uint32_t end = host_stub_millis + ms;
    while(host_stub_millis < end) {
        host_stub_millis += 20;
        triada_ui_tick(g_ui);
    }
}

static void key(TriadaKey k, TriadaKeyEvent ev, uint32_t wait_ms) {
    triada_ui_input(g_ui, k, ev);
    g_steps++;
    advance(wait_ms);
}

static void k_up(void) {
    key(TRIADA_KEY_UP, TRIADA_KEY_SHORT, 30);
}
static void k_down(void) {
    key(TRIADA_KEY_DOWN, TRIADA_KEY_SHORT, 30);
}
static void k_left(void) {
    key(TRIADA_KEY_LEFT, TRIADA_KEY_SHORT, 30);
}
static void k_right(void) {
    key(TRIADA_KEY_RIGHT, TRIADA_KEY_SHORT, 30);
}
static void k_ok(void) {
    key(TRIADA_KEY_OK, TRIADA_KEY_SHORT, 60);
}
static void k_oklong(void) {
    key(TRIADA_KEY_OK, TRIADA_KEY_LONG, 60);
}
static void k_back(void) {
    key(TRIADA_KEY_BACK, TRIADA_KEY_SHORT, 60);
}

/* Hold UP = Back is delivered as a BACK short event; used to pop screens. */
static void back_to_desktop(void) {
    for(int i = 0; i < 6; i++) {
        k_back();
        advance(260);
    }
}

static void open_menu(void) {
    k_ok(); /* desktop -> menu */
    advance(260);
}

static void open_app(int app_index) {
    open_menu();
    for(int i = 0; i < app_index; i++) k_down();
    k_ok();
    advance(260);
}

static void write_text_file(const char* path, const char* text) {
    FILE* f = fopen(path, "wb");
    if(f) {
        fwrite(text, 1, strlen(text), f);
        fclose(f);
    }
}

static void setup_sd_fixture(void) {
    host_mkdir("/sdcard");
    host_mkdir("/sdcard/infrared");
    host_mkdir("/sdcard/subghz");
    host_mkdir("/sdcard/subdir");
    write_text_file("/sdcard/readme.txt",
                    "TriadaOS smoke test file\nsecond line of text\nthird line\n"
                    "a rather long line that should be clipped by the preview renderer when shown on a 320px screen\n");
    FILE* f = fopen("/sdcard/data.bin", "wb");
    if(f) {
        unsigned char buf[64];
        for(int i = 0; i < 64; i++) buf[i] = (unsigned char)(i * 37 + 11);
        fwrite(buf, 1, sizeof(buf), f);
        fclose(f);
    }
    write_text_file("/sdcard/subdir/inner.txt", "inner file inside a subdirectory\n");
    write_text_file("/sdcard/infrared/test.ir", "Filetype: IR signals file\nVersion: 1\n");
    write_text_file("/sdcard/subghz/test.sub", "Filetype: Flopper SubGhz Key File\n");
}

static void cleanup_sd_fixture(void) {
    remove("/sdcard/readme.txt");
    remove("/sdcard/data.bin");
    remove("/sdcard/subdir/inner.txt");
    remove("/sdcard/infrared/test.ir");
    remove("/sdcard/subghz/test.sub");
    _rmdir("/sdcard/subdir");
    _rmdir("/sdcard/infrared");
    _rmdir("/sdcard/subghz");
    _rmdir("/sdcard");
}

/* Sweep every row of a list screen: down x N pressing OK every other row. */
static void sweep_list(int rows) {
    for(int i = 0; i < rows; i++) {
        k_ok();
        advance(80);
        k_down();
    }
}

/* ---- scripted tours ---- */

static void tour_menu_walk(void) {
    open_menu();
    for(int i = 0; i < 12; i++) k_down();
    for(int i = 0; i < 12; i++) k_up();
    advance(300);
    back_to_desktop();
}

static void tour_system(void) {
    open_app(6);
    sweep_list(10); /* battery/theme/brightness/dim/sleep/rows/logs/sd/mem/version */
    k_up();
    k_up();
    k_up(); /* back to Theme row */
    for(int i = 0; i < 8; i++) k_ok(); /* cycle through all themes */
    advance(200);
    for(int r = 0; r < 8; r++) k_down();
    k_ok(); /* reset item -> confirm */
    advance(100);
    k_up(); /* cancel confirm */
    k_oklong(); /* confirm dialog */
    advance(120);
    k_ok(); /* confirm yes */
    advance(200);
    back_to_desktop();
}

static void tour_selftest(void) {
    open_app(7);
    k_down();
    k_down();
    k_up();
    k_ok(); /* rerun */
    advance(100);
    back_to_desktop();
}

static void tour_files(void) {
    open_app(5);
    advance(200);
    /* entries: dirs first (infrared, subdir, subghz) then files (data.bin, readme.txt) */
    k_ok(); /* open dir */
    advance(150);
    k_left(); /* go up */
    advance(150);
    k_down();
    k_down();
    k_down(); /* data.bin */
    k_ok(); /* preview hex */
    advance(150);
    k_down();
    k_up();
    k_back(); /* close preview */
    advance(200);
    k_down();
    k_ok(); /* readme.txt preview text */
    advance(150);
    k_down();
    k_down();
    k_back();
    advance(200);
    k_back(); /* leave files */
    advance(260);
}

static void tour_wifi(void) {
    open_app(2);
    /* Sync time screen: one network step per tick, live log; stub NTP answers */
    k_ok(); /* Sync time (SNTP) -> WiFi time sync screen */
    advance(1100); /* connect + 800 ms link-settle step + NTP */
    k_ok(); /* SEL close when done -> WiFi menu */
    advance(260);
    /* Phone time hotspot (row 1): SoftAP + captive page, phone sends clock */
    k_down();
    k_ok(); /* Phone time hotspot screen: AP starts */
    advance(800); /* stub polls: page served, then time set from phone */
    k_ok();
    k_back(); /* stops the AP */
    advance(260);
    /* Edit credentials: keyboard (QWERTY) -> type -> next keyboard -> save */
    k_down();
    k_down();
    k_down(); /* Edit row (index 4) */
    k_ok();
    advance(300);
    k_ok();
    k_right();
    k_ok();
    k_down();
    k_ok();
    k_oklong(); /* SSID done -> password keyboard */
    advance(300);
    k_ok();
    k_ok();
    k_oklong(); /* password done -> saved */
    advance(300);
    /* Scan networks (row 2): SEL connects to the picked AP + SNTP sync,
     * hold SEL rescans. Stub list: home_net (WPA2), cafe-wifi (open). */
    k_up();
    k_up();
    k_ok();
    advance(300);
    k_oklong(); /* hold SEL: rescan */
    advance(300);
    k_down(); /* cafe-wifi (open) */
    k_ok(); /* connect -> sync screen, no password prompt */
    advance(1100); /* connect + settle + NTP */
    k_ok(); /* close sync screen -> back to scan */
    advance(260);
    k_up(); /* home_net (WPA2) */
    k_ok(); /* password keyboard (QWERTY) */
    advance(300);
    k_ok(); /* type a character */
    k_right();
    k_ok();
    k_oklong(); /* done -> sync screen for the picked network */
    advance(1100);
    k_ok(); /* close sync -> scan */
    advance(260);
    k_back(); /* -> WiFi menu */
    advance(260);
    /* Deauth AP picker (row 3) */
    k_down();
    k_ok();
    advance(300);
    k_ok(); /* pick AP -> clients */
    advance(300);
    k_down();
    k_ok(); /* deauth -> confirm */
    advance(100);
    k_ok(); /* confirm */
    advance(300);
    back_to_desktop();
}

static void tour_ir(void) {
    open_app(4);
    k_ok(); /* Learn remote */
    advance(600); /* rx_poll returns a frame, decode succeeds */
    k_ok(); /* send last */
    advance(150);
    k_oklong(); /* save to SD */
    advance(200);
    k_left(); /* learn again */
    advance(300);
    k_back();
    advance(260);
    k_down();
    k_ok(); /* Saved remotes -> list */
    advance(300);
    k_ok(); /* first .ir -> signals list */
    advance(300);
    k_ok(); /* SEL now sends the highlighted signal right away */
    advance(150);
    k_oklong(); /* hold SEL still opens the details card */
    advance(300);
    k_ok(); /* send from details */
    advance(150);
    k_back();
    advance(260);
    k_back();
    advance(260);
    k_back();
    advance(260);
    /* Universal remotes (synthetic TV library: Power x3, Mute x1, Fade x0) */
    k_down();
    k_ok(); /* Universal remotes -> categories (row 0 = Speed: Slow 0.8s) */
    advance(300);
    k_ok(); /* Speed: Slow -> Fast 0.3s */
    k_ok(); /* Speed: Fast -> Turbo */
    k_right(); /* Speed: Turbo -> Slow */
    k_left(); /* Speed: Slow -> Turbo */
    k_down(); /* TVs */
    k_ok(); /* TVs -> buttons */
    advance(300);
    k_ok(); /* Power -> brute-force test screen (Turbo) */
    advance(300); /* Turbo sweeps the 3 candidates back-to-back -> DONE */
    k_ok(); /* DONE: restart */
    advance(100);
    k_oklong(); /* hold SEL: speed Turbo -> Slow */
    advance(100);
    k_down(); /* next candidate + send */
    k_left(); /* previous candidate + send */
    k_right(); /* next candidate + send */
    k_ok(); /* resend current */
    advance(150);
    k_up(); /* resume auto-scan at Slow */
    advance(1000);
    k_back(); /* -> buttons */
    advance(260);
    k_down();
    k_down();
    k_ok(); /* Fade has no signals -> toast */
    advance(200);
    k_back(); /* -> categories */
    advance(260);
    k_down(); /* Audio */
    k_ok(); /* Audio -> buttons (asset missing -> all zero) */
    advance(300);
    k_ok(); /* toast No signals */
    advance(200);
    k_back(); /* -> categories */
    advance(260);
    k_back(); /* -> root menu */
    advance(260);
    /* IR jammer (root selection is still on Universal) */
    k_down();
    k_ok(); /* IR jammer screen */
    advance(300);
    k_ok(); /* cycle carrier */
    k_down();
    k_ok(); /* toggle mode */
    k_down();
    k_ok(); /* start */
    advance(150);
    k_ok(); /* stop */
    advance(150);
    k_left();
    k_right();
    k_back();
    advance(260);
    back_to_desktop();
}

static void tour_subghz(void) {
    open_app(0);
    /* Read (receiver): stub analyzer yields CAME, RSSI stub gives a live level */
    k_ok();
    advance(1100);
    k_down();
    k_up();
    k_ok(); /* signal info */
    advance(300);
    k_down(); /* Save .sub */
    k_ok();
    advance(300);
    k_ok();
    k_oklong(); /* save -> toast */
    advance(300);
    k_up(); /* Send */
    k_ok();
    advance(200);
    k_down();
    k_down(); /* Delete */
    k_ok(); /* delete -> back to receiver */
    advance(300);
    /* Config (hold SEL): frequency picker, modulation, hopping, Bin RAW, reset */
    k_oklong();
    advance(300);
    k_right(); /* quick frequency cycle (row 0) */
    k_ok(); /* frequency picker */
    advance(300);
    k_down();
    k_ok(); /* select next favorite -> back to config */
    advance(300);
    k_down();
    k_ok(); /* modulation toggle */
    k_down();
    k_right(); /* hopping threshold */
    k_down();
    k_ok(); /* Bin RAW ON */
    k_down();
    k_ok(); /* Reset to default */
    k_back(); /* config -> receiver resumes */
    advance(1200);
    k_left(); /* config again (LEFT chord) */
    advance(300);
    k_down();
    k_down();
    k_down();
    k_ok(); /* Bin RAW ON again */
    k_back();
    advance(1400);
    k_right(); /* quick modulation toggle */
    advance(400);
    k_back(); /* receiver -> subghz menu */
    advance(300);
    /* Read RAW */
    k_down();
    k_ok();
    advance(300);
    k_oklong(); /* Read RAW config: freq, modulation, RSSI threshold */
    advance(300);
    k_right();
    k_down();
    k_ok();
    k_down();
    k_right();
    k_left();
    k_back();
    advance(300);
    k_ok(); /* REC */
    advance(700);
    k_ok(); /* Stop -> IDLE */
    advance(200);
    k_ok(); /* Send once */
    advance(200);
    k_oklong(); /* repeat send */
    advance(260);
    k_ok(); /* stop repeating */
    advance(120);
    k_right();
    k_ok(); /* Save -> keyboard */
    advance(300);
    k_ok();
    k_oklong();
    advance(300);
    k_left();
    k_left();
    k_ok(); /* Erase -> START */
    advance(300);
    k_ok(); /* REC again */
    advance(700);
    k_back(); /* Stop -> IDLE */
    advance(200);
    k_back(); /* NEEDSAVE */
    advance(200);
    k_ok(); /* Save -> keyboard */
    advance(300);
    k_oklong(); /* saved -> IDLE */
    advance(300);
    k_back(); /* back to subghz menu */
    advance(300);
    /* Read weather station */
    k_down();
    k_ok();
    advance(1400);
    k_down();
    k_up();
    k_left();
    advance(1300);
    k_right();
    advance(1300);
    k_back();
    advance(300);
    /* Bruteforce */
    k_down();
    k_ok();
    advance(300);
    sweep_list(6);
    k_ok(); /* start */
    advance(500);
    k_ok(); /* stop */
    advance(150);
    k_back();
    advance(300);
    /* Saved (.sub files) */
    k_down();
    k_ok();
    advance(300);
    k_ok(); /* file -> detail */
    advance(300);
    k_ok(); /* replay */
    advance(150);
    k_oklong(); /* analyze */
    advance(300);
    k_back();
    advance(300);
    k_back();
    advance(300);
    /* Analyzer */
    k_down();
    k_ok();
    advance(300);
    k_back();
    advance(300);
    /* Frequency analyzer */
    k_down();
    k_ok();
    advance(500);
    k_left();
    k_right();
    k_back();
    advance(300);
    /* RF Spectrogram */
    k_down();
    k_ok();
    advance(500);
    k_right();
    k_left();
    k_ok(); /* pause */
    advance(150);
    k_ok(); /* resume */
    advance(400);
    k_back();
    advance(300);
    /* RF Spectrum (bars) */
    k_down();
    k_ok();
    advance(500);
    k_left();
    k_right();
    k_back();
    advance(300);
    /* Chip status */
    k_down();
    k_ok();
    advance(200);
    k_back();
    advance(300);
    back_to_desktop();
}

static void tour_nrf24(void) {
    open_app(1);
    k_ok(); /* spectrum */
    advance(400);
    k_back();
    advance(260);
    k_down();
    k_ok(); /* jammer */
    advance(300);
    sweep_list(10);
    for(int i = 0; i < 10; i++) k_up();
    for(int i = 0; i < 8; i++) k_down(); /* RUN row */
    k_ok(); /* start */
    advance(600);
    k_left();
    k_ok(); /* stop */
    advance(200);
    k_back();
    advance(260);
    k_down();
    k_ok(); /* BLE spam */
    advance(300);
    k_ok(); /* start a mode */
    advance(500);
    k_down();
    k_ok(); /* stop */
    k_back();
    advance(260);
    k_down();
    k_ok(); /* MouseJack scan */
    advance(700);
    k_ok(); /* attack screen */
    advance(300);
    k_ok(); /* keyboard */
    advance(300);
    k_ok();
    k_oklong(); /* inject */
    advance(300);
    k_back();
    advance(300);
    k_back();
    advance(260);
    k_down();
    k_ok(); /* ESB sniffer */
    advance(800);
    k_ok(); /* packet detail */
    advance(200);
    k_back();
    advance(260);
    k_back();
    advance(260);
    k_down();
    k_ok(); /* diag */
    advance(200);
    k_back();
    advance(260);
    back_to_desktop();
}

static void tour_ble(void) {
    open_app(3);
    k_ok(); /* scan */
    advance(300);
    k_ok(); /* rescan */
    advance(300);
    k_back();
    advance(260);
    k_down();
    k_ok(); /* spam */
    advance(300);
    k_ok(); /* start */
    k_down();
    k_ok(); /* stop */
    k_back();
    advance(260);
    k_down();
    k_ok(); /* status toast */
    advance(100);
    back_to_desktop();
}

static void fuzz_random(int iterations) {
    static const TriadaKey keys[7] = {TRIADA_KEY_UP, TRIADA_KEY_DOWN, TRIADA_KEY_DOWN,
                                      TRIADA_KEY_OK, TRIADA_KEY_BACK, TRIADA_KEY_LEFT,
                                      TRIADA_KEY_RIGHT};
    static const int weights[7] = {18, 30, 4, 22, 9, 5, 5};
    for(int i = 0; i < iterations; i++) {
        uint32_t r = rnd() % 100;
        int pick = 0;
        int acc = 0;
        for(int w = 0; w < 7; w++) {
            acc += weights[w];
            if((int)r < acc) {
                pick = w;
                break;
            }
        }
        TriadaKeyEvent ev = TRIADA_KEY_SHORT;
        if(keys[pick] == TRIADA_KEY_DOWN && (rnd() % 5) == 0) ev = TRIADA_KEY_REPEAT;
        TriadaKey k = keys[pick];
        if(k == TRIADA_KEY_OK && (rnd() % 23) == 0) ev = TRIADA_KEY_LONG;
        triada_ui_input(g_ui, k, ev);
        g_steps++;
        advance(10 + (rnd() % 90));
        if((rnd() % 40) == 0) {
            /* occasionally reset to a known place by backing out */
            for(int b = 0; b < 4; b++) {
                triada_ui_input(g_ui, TRIADA_KEY_BACK, TRIADA_KEY_SHORT);
                advance(120);
            }
        }
        if((i % 20000) == 0) printf("  fuzz %d/%d steps=%d\n", i, iterations, g_steps);
    }
}

int main(void) {
    printf("TriadaOS host interaction smoke test\n");
    triada_apps_register();
    TriadaUiPlatform p;
    memset(&p, 0, sizeof(p));
    p.millis = hook_millis;
    p.fb_alloc = hook_fb_alloc;
    p.fb_free = hook_fb_free;
    p.get_datetime = hook_datetime;
    p.get_battery = hook_battery;
    p.get_sd_info = hook_sd;
    p.get_mem = hook_mem;
    p.get_version = hook_version;
    p.self_test = hook_selftest;
    p.settings_changed = hook_settings;
    p.factory_reset = hook_factory_reset;
    p.get_wallpaper = hook_wallpaper;
    TriadaSettings s;
    memset(&s, 0, sizeof(s));
    s.brightness = 80;
    s.dim_sec = 180;
    s.sleep_sec = 300;
    s.list_rows = 7;
    s.log_level = 3;
    strcpy(s.theme, "dark-blue");

    setup_sd_fixture();
    g_ui = triada_ui_create(&p, &s);
    if(!g_ui) {
        printf("FAIL: ui create\n");
        return 1;
    }
    advance(200);

    struct {
        const char* name;
        void (*fn)(void);
    } tours[] = {
        {"menu walk", tour_menu_walk}, {"system", tour_system},   {"selftest", tour_selftest},
        {"files", tour_files},         {"wifi", tour_wifi},       {"ir", tour_ir},
        {"subghz", tour_subghz},       {"nrf24", tour_nrf24},     {"ble", tour_ble},
    };
    for(size_t i = 0; i < sizeof(tours) / sizeof(tours[0]); i++) {
        int before = g_steps;
        tours[i].fn();
        printf("[ OK ] tour %-10s (%d steps)\n", tours[i].name, g_steps - before);
    }

    printf("fuzzing random interactions...\n");
    fuzz_random(60000);
    printf("[ OK ] fuzz 60000 iterations (%d total steps)\n", g_steps);

    if(!triada_ui_framebuffer(g_ui)) {
        printf("FAIL: framebuffer null\n");
        return 1;
    }
    triada_ui_destroy(g_ui);
    cleanup_sd_fixture();
    printf("RESULT: PASS\n");
    return 0;
}
