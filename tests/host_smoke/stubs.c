/* Auto-generated host stubs for the TriadaOS UI smoke test.
 * Every backend/board symbol used by triada_apps resolves here. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "triada_wifi.h"
#include "triada_ble.h"
#include "triada_nrf24.h"
#include "triada_subghz.h"
#include "triada_weather.h"
#include "triada_ir.h"
#include "triada_board.h"

uint32_t host_stub_millis = 0;

size_t triada_wifi_build_deauth_frame(uint8_t out_frame[TRIADA_WIFI_DEAUTH_FRAME_LEN], const uint8_t dest[TRIADA_WIFI_MAC_LEN], const uint8_t bssid[TRIADA_WIFI_MAC_LEN], uint8_t reason) {
    (void)out_frame;
    (void)dest;
    (void)bssid;
    (void)reason;
    return 0;
}

bool triada_wifi_parse_frame(const uint8_t*frame, size_t len, triada_wifi_frame_info_t*out) {
    (void)frame;
    (void)len;
    (void)out;
    return 0;
}

bool triada_wifi_frame_station(const triada_wifi_frame_info_t*info, uint8_t out_sta[TRIADA_WIFI_MAC_LEN], uint8_t out_bssid[TRIADA_WIFI_MAC_LEN]) {
    (void)info;
    (void)out_sta;
    (void)out_bssid;
    return 0;
}

bool triada_wifi_mac_is_client(const uint8_t mac[TRIADA_WIFI_MAC_LEN]) {
    (void)mac;
    return 0;
}

bool triada_wifi_mac_equal(const uint8_t a[TRIADA_WIFI_MAC_LEN], const uint8_t b[TRIADA_WIFI_MAC_LEN]) {
    (void)a;
    (void)b;
    return 0;
}

bool triada_wifi_init(void) {
    return 0;
}

void triada_wifi_deinit(void) {
    (void)0;
}

void triada_wifi_ntp_build_request(uint8_t pkt[48]) {
    (void)pkt;
    (void)0;
}

bool triada_wifi_ntp_parse_reply(const uint8_t pkt[48], size_t len, int64_t*out_epoch, uint32_t*out_us) {
    (void)pkt;
    (void)len;
    (void)out_epoch;
    (void)out_us;
    return 0;
}

bool triada_wifi_http_date_parse(const char*value, int64_t*out_epoch) {
    (void)value;
    (void)out_epoch;
    return 0;
}

int triada_wifi_deauth(const uint8_t bssid[TRIADA_WIFI_MAC_LEN], const uint8_t*clients, size_t count, uint32_t burst_ms) {
    (void)bssid;
    (void)clients;
    (void)count;
    (void)burst_ms;
    return 0;
}

void triada_ble_deinit(void) {
    (void)0;
}

bool triada_ble_is_spamming(void) {
    return 0;
}

bool triada_ble_is_scanning(void) {
    return 0;
}

void triada_ble_core_seed(uint32_t seed) {
    (void)seed;
    (void)0;
}

size_t triada_ble_core_build_adv(triada_ble_spam_mode_t mode, uint8_t*buf, size_t cap, uint8_t rnd_addr[6]) {
    (void)mode;
    (void)buf;
    (void)cap;
    (void)rnd_addr;
    return 0;
}

const char* triada_ble_core_last_label(void) {
    return NULL;
}

size_t triada_ble_core_parse_name(const uint8_t*adv, size_t len, char*out, size_t cap) {
    (void)adv;
    (void)len;
    (void)out;
    (void)cap;
    return 0;
}

bool triada_ble_core_format_addr(const uint8_t addr[6], char*out, size_t cap) {
    (void)addr;
    (void)out;
    (void)cap;
    return 0;
}

void triada_nrf24_spectrum_set_rate(triada_nrf24_t*dev, uint8_t data_rate) {
    (void)dev;
    (void)data_rate;
    (void)0;
}

const uint8_t* triada_nrf_jam_preset_channels(triada_nrf_jam_preset_t preset, size_t*count) {
    (void)preset;
    (void)count;
    return NULL;
}

uint32_t triada_nrf_jam_sweeps(const triada_nrf24_t*dev) {
    (void)dev;
    return 0;
}

bool triada_nrf_mj_send_key(triada_nrf24_t*dev, const triada_nrf_mj_target_t*target, uint8_t modifier, uint8_t hid_usage) {
    (void)dev;
    (void)target;
    (void)modifier;
    (void)hid_usage;
    return 0;
}

bool triada_nrf_hid_ascii(uint8_t c, uint8_t*modifier, uint8_t*usage) {
    (void)c;
    (void)modifier;
    (void)usage;
    return 0;
}

size_t triada_nrf_hid_ascii_to_reports(const char*text, uint8_t*out_mod, uint8_t*out_usage, size_t max) {
    (void)text;
    (void)out_mod;
    (void)out_usage;
    (void)max;
    return 0;
}

uint16_t triada_nrf_crc16_update(uint16_t crc, uint8_t value, uint8_t bits) {
    (void)crc;
    (void)value;
    (void)bits;
    return 0;
}

bool triada_nrf_esb_parse(const uint8_t*raw, size_t size, triada_nrf_esb_packet_t*pkt) {
    (void)raw;
    (void)size;
    (void)pkt;
    return 0;
}

uint8_t triada_subghz_version(triada_subghz_t*dev) {
    (void)dev;
    return 0;
}

bool triada_subghz_reset(triada_subghz_t*dev) {
    (void)dev;
    return 0;
}

const char* triada_subghz_preset_name(triada_subghz_preset_t preset) {
    (void)preset;
    return NULL;
}

bool triada_subghz_preset_from_name(const char*name, triada_subghz_preset_t*out) {
    (void)name;
    (void)out;
    return 0;
}

bool triada_subghz_set_frequency(triada_subghz_t*dev, uint32_t freq_hz) {
    (void)dev;
    (void)freq_hz;
    return 0;
}

uint32_t triada_subghz_freq_to_reg(uint32_t freq_hz) {
    (void)freq_hz;
    return 0;
}

uint32_t triada_subghz_reg_to_freq(uint32_t reg) {
    (void)reg;
    return 0;
}

void triada_subghz_reg_to_bytes(uint32_t reg, uint8_t out[3]) {
    (void)reg;
    (void)out;
    (void)0;
}

int8_t triada_subghz_rssi_raw_to_dbm(uint8_t raw) {
    (void)raw;
    return 0;
}

void triada_subghz_rec_reset(triada_subghz_t*dev) {
    (void)dev;
    (void)0;
}

void triada_subghz_rec_feed(triada_subghz_t*dev, uint8_t level, uint32_t duration_us) {
    (void)dev;
    (void)level;
    (void)duration_us;
    (void)0;
}

size_t triada_subghz_rec_drain(triada_subghz_t*dev, uint16_t*out, size_t max) {
    (void)dev;
    (void)out;
    (void)max;
    return 0;
}

size_t triada_subghz_replay_plan(const uint16_t*durations_us, size_t count, uint8_t first_level, uint8_t repeats, triada_subghz_pulse_t*out, size_t max) {
    (void)durations_us;
    (void)count;
    (void)first_level;
    (void)repeats;
    (void)out;
    (void)max;
    return 0;
}

size_t triada_subghz_pwm_build(uint32_t key, uint8_t bits, uint16_t te, uint16_t*out, size_t cap) {
    (void)key;
    (void)bits;
    (void)te;
    (void)out;
    (void)cap;
    return 0;
}

void triada_subghz_signal_init(triada_subghz_signal_t*sig) {
    (void)sig;
    (void)0;
}

void triada_subghz_signal_free(triada_subghz_signal_t*sig) {
    (void)sig;
    (void)0;
}

void triada_subghz_esp_detach(void) {
    (void)0;
}

size_t triada_weather_protocol_count(void) {
    return 0;
}

const char* triada_weather_protocol_name(size_t index) {
    (void)index;
    return NULL;
}

void triada_ir_signal_init(triada_ir_signal_t*sig) {
    (void)sig;
    (void)0;
}

bool triada_ir_signal_set_raw(triada_ir_signal_t*sig, const uint16_t*timings, size_t count, uint16_t frequency_hz, float duty_cycle) {
    (void)sig;
    (void)timings;
    (void)count;
    (void)frequency_hz;
    (void)duty_cycle;
    return 0;
}

const char* triada_ir_protocol_name(triada_ir_protocol_t p) {
    (void)p;
    return NULL;
}

uint32_t triada_ir_protocol_frequency_hz(triada_ir_protocol_t p) {
    (void)p;
    return 0;
}

float triada_ir_protocol_duty_cycle(triada_ir_protocol_t p) {
    (void)p;
    return 0;
}

bool triada_ir_encode(const triada_ir_signal_t*sig, uint16_t*out_us, size_t max, size_t*count) {
    (void)sig;
    (void)out_us;
    (void)max;
    (void)count;
    return 0;
}

bool triada_ir_tx_send(const uint16_t*timings_us, size_t count, uint32_t carrier_hz, float duty) {
    (void)timings_us;
    (void)count;
    (void)carrier_hz;
    (void)duty;
    return 0;
}

void triada_ir_hw_init(void) {
    (void)0;
}

bool triada_board_init(void) {
    return 0;
}

void triada_board_flush(const uint16_t*fb) {
    (void)fb;
    (void)0;
}

void triada_board_set_backlight(uint8_t pct) {
    (void)pct;
    (void)0;
}

uint8_t triada_board_get_brightness(void) {
    return 0;
}

bool triada_board_poll_input(TriadaKey*key, TriadaKeyEvent*ev) {
    (void)key;
    (void)ev;
    return 0;
}

bool triada_board_battery(int*pct, float*volts, bool*charging) {
    (void)pct;
    (void)volts;
    (void)charging;
    return 0;
}

const uint16_t* triada_board_wallpaper(void) {
    return NULL;
}

void triada_board_mem(uint32_t*heap_free, uint32_t*heap_largest, uint32_t*psram_free) {
    (void)heap_free;
    (void)heap_largest;
    (void)psram_free;
    (void)0;
}

bool triada_board_datetime(TriadaDateTime*dt) {
    (void)dt;
    return 0;
}

void triada_board_settings_defaults(TriadaSettings*s) {
    (void)s;
    (void)0;
}

void triada_board_settings_load(TriadaSettings*s) {
    (void)s;
    (void)0;
}

void triada_board_settings_save(const TriadaSettings*s) {
    (void)s;
    (void)0;
}

void triada_board_factory_reset(void) {
    (void)0;
}

void triada_board_self_test(char*out, size_t cap) {
    (void)out;
    (void)cap;
    (void)0;
}

void triada_board_activity(void) {
    (void)0;
}

bool triada_board_idle_tick(const TriadaSettings*s) {
    (void)s;
    return 0;
}

void triada_board_sleep_now(void) {
    (void)0;
}



/* ---- Behaviour overrides: plausible fake data so every screen path runs ---- */
static uint32_t s_call_ctr;
static uint32_t s_sg_poll_ctr;
static const char* st_name_pick(const char* const* names, int n, int i) { return names[i % n]; }

bool triada_wifi_parse_creds(const char* text, char* ssid, size_t ssid_cap, char* pass, size_t pass_cap) {
    (void)text;
    if(ssid && ssid_cap) snprintf(ssid, ssid_cap, "testnet");
    if(pass && pass_cap) snprintf(pass, pass_cap, "secret");
    return true;
}
bool triada_wifi_connect(const char* ssid, const char* pass, uint32_t timeout_ms) {
    (void)ssid; (void)pass; (void)timeout_ms; return true;
}
void triada_wifi_disconnect(void) {}
bool triada_wifi_is_connected(void) { return true; }
uint8_t triada_wifi_last_disconnect_reason(void) { return 0; }
const char* triada_wifi_last_net_error(void) { return "timeout"; }
bool triada_wifi_sntp_sync(uint32_t timeout_ms) { (void)timeout_ms; return true; }
static bool s_stub_ap_on;
static int s_stub_ap_polls;
static char s_stub_ap_status[40] = "waiting for phone";
bool triada_wifi_ap_start(const char* ssid) {
    (void)ssid;
    s_stub_ap_on = true;
    s_stub_ap_polls = 0;
    snprintf(s_stub_ap_status, sizeof(s_stub_ap_status), "waiting for phone");
    return true;
}
void triada_wifi_ap_stop(void) { s_stub_ap_on = false; }
bool triada_wifi_ap_poll(int64_t* out_epoch) {
    if(!s_stub_ap_on) return false;
    s_stub_ap_polls++;
    if(s_stub_ap_polls == 3) {
        snprintf(s_stub_ap_status, sizeof(s_stub_ap_status), "phone opened page");
    }
    if(s_stub_ap_polls >= 6) {
        snprintf(s_stub_ap_status, sizeof(s_stub_ap_status), "time set from phone");
        if(out_epoch) *out_epoch = 1798525348LL;
        return s_stub_ap_polls == 6;
    }
    return false;
}
const char* triada_wifi_ap_status(void) { return s_stub_ap_status; }
bool triada_wifi_ntp_query(const char* host, uint32_t timeout_ms, int64_t* out_epoch, uint32_t* out_us) {
    (void)host; (void)timeout_ms;
    s_call_ctr++;
    if(out_epoch) *out_epoch = 1798525348LL + (int64_t)(s_call_ctr % 100);
    if(out_us) *out_us = 250000u;
    return true;
}
bool triada_wifi_http_time_query(const char* host, uint16_t port, uint32_t timeout_ms, int64_t* out_epoch) {
    (void)host; (void)port; (void)timeout_ms;
    s_call_ctr++;
    if(out_epoch) *out_epoch = 1798525348LL + (int64_t)(s_call_ctr % 100);
    return true;
}
bool triada_wifi_set_epoch(int64_t epoch, uint32_t usec) { (void)epoch; (void)usec; return epoch > 1577836800LL; }
bool triada_wifi_describe_link(char* out, size_t cap) {
    if(out && cap) snprintf(out, cap, "ip=192.168.1.50 gw=192.168.1.1 dns=192.168.1.1");
    return true;
}
int triada_wifi_scan_ex(triada_wifi_ap_ext_t* out, size_t max) {
    if(!out || max == 0) return -1;
    static const char* const names[3] = {"home_net", "cafe-wifi", "neighbour"};
    static const int8_t rssi[3] = {-45, -72, -88};
    size_t n = max < 3 ? max : 3;
    for(size_t i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].ap.ssid, sizeof(out[i].ap.ssid), "%s", names[i]);
        out[i].ap.rssi = rssi[i];
        out[i].ap.channel = (uint8_t)(1 + i * 5);
        out[i].ap.authmode = (uint8_t)(i == 1 ? 0 : 3);
        out[i].bssid[0] = 0xAA; out[i].bssid[5] = (uint8_t)i;
    }
    return (int)n;
}
int triada_wifi_scan(triada_wifi_ap_t* out, size_t max) {
    if(!out || max == 0) return -1;
    size_t n = max < 3 ? max : 3;
    for(size_t i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].ssid, sizeof(out[i].ssid), "net %u", (unsigned)i);
        out[i].rssi = (int8_t)(-40 - (int)i * 15);
        out[i].channel = (uint8_t)(1 + i * 4);
        out[i].authmode = 3;
    }
    return (int)n;
}
int triada_wifi_ap_clients(const uint8_t bssid[TRIADA_WIFI_MAC_LEN], uint8_t (*clients)[TRIADA_WIFI_MAC_LEN], size_t max_clients, uint32_t listen_ms) {
    (void)bssid; (void)listen_ms;
    if(!clients || max_clients == 0) return 0;
    size_t n = max_clients < 2 ? max_clients : 2;
    for(size_t i = 0; i < n; i++) {
        memset(clients[i], 0, TRIADA_WIFI_MAC_LEN);
        clients[i][0] = 0x02; clients[i][5] = (uint8_t)(0x10 + i);
    }
    return (int)n;
}
int triada_wifi_deauth_ex(const uint8_t bssid[TRIADA_WIFI_MAC_LEN], uint8_t channel, const uint8_t* clients, size_t count, uint32_t burst_ms) {
    (void)bssid; (void)channel; (void)clients; (void)count; (void)burst_ms; return 42;
}

bool triada_ble_init(void) { return true; }
bool triada_ble_is_ready(void) { return true; }
int triada_ble_scan(triada_ble_dev_t* out, size_t max, uint32_t duration_ms) {
    (void)duration_ms;
    if(!out || max == 0) return -1;
    size_t n = max < 3 ? max : 3;
    for(size_t i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        if(i == 1) snprintf(out[i].name, sizeof(out[i].name), "Mi Band 7");
        else if(i == 2) snprintf(out[i].name, sizeof(out[i].name), "very long device name that will be truncated");
        out[i].addr[0] = 0x11; out[i].addr[5] = (uint8_t)i;
        out[i].rssi = (int8_t)(-50 - (int)i * 14);
    }
    return (int)n;
}
bool triada_ble_spam_start(triada_ble_spam_mode_t mode, uint32_t interval_ms) { (void)mode; (void)interval_ms; return true; }
void triada_ble_spam_stop(void) {}
const char* triada_ble_spam_mode_name(triada_ble_spam_mode_t mode) {
    static const char* const names[] = {"Apple", "Google", "Samsung", "Microsoft", "Random", "All"};
    if((int)mode < 0 || (int)mode > 5) return "?";
    return names[mode];
}

bool triada_nrf24_init(triada_nrf24_t* dev, const triada_nrf24_transport_t* t) { (void)dev; (void)t; return true; }
bool triada_nrf24_probe(triada_nrf24_t* dev) { (void)dev; return true; }
void triada_nrf24_power_down(triada_nrf24_t* dev) { (void)dev; }
void triada_nrf24_diag(triada_nrf24_t* dev, char* out, size_t cap) {
    (void)dev; if(out && cap) snprintf(out, cap, "CFG=0x0E RF=0x07 CH=42 STA=0x0E FIFO=0x11 OBS=0 RPD=0 AA=0xE7.. FEAT=0x01 AW=3");
}
bool triada_nrf24_spectrum_scan(triada_nrf24_t* dev, uint8_t ch_start, uint8_t* out, size_t count, uint16_t listen_us) {
    (void)dev; (void)listen_us;
    s_call_ctr++;
    for(size_t i = 0; i < count; i++) out[i] = (uint8_t)((((i * 7 + s_call_ctr) % 23) < 4) ? 1 : 0);
    (void)ch_start;
    return true;
}
void triada_nrf_jam_defaults(triada_nrf_jam_cfg_t* cfg, triada_nrf_jam_preset_t preset) { if(cfg) { memset(cfg, 0, sizeof(*cfg)); cfg->preset = preset; } }
const char* triada_nrf_jam_preset_name(triada_nrf_jam_preset_t preset) {
    static const char* const names[] = {"BT Classic", "BLE Data", "BLE Adv", "Mouse 2.4G", "Full 2.4G", "WiFi", "Fixed ch"};
    if((int)preset < 0 || (int)preset >= 7) return "?";
    return names[preset];
}
const char* triada_nrf_jam_strategy_name(triada_nrf_jam_strategy_t strategy) {
    static const char* const names[] = {"AUTO", "CW", "CW_REUSE", "FLOOD", "NOACK"};
    if((int)strategy < 0 || (int)strategy >= 5) return "?";
    return names[strategy];
}
bool triada_nrf_jam_start(triada_nrf24_t* dev, const triada_nrf_jam_cfg_t* cfg) { (void)dev; (void)cfg; return true; }
bool triada_nrf_jam_start_list(triada_nrf24_t* dev, const triada_nrf_jam_cfg_t* cfg, const uint8_t* channels, size_t count) {
    (void)dev; (void)cfg; (void)channels; (void)count; return true;
}
void triada_nrf_jam_step(triada_nrf24_t* dev, uint32_t budget_us) { (void)dev; (void)budget_us; s_call_ctr++; }
void triada_nrf_jam_stop(triada_nrf24_t* dev) { (void)dev; }
uint32_t triada_nrf_jam_hops(const triada_nrf24_t* dev) { (void)dev; return 12345u + s_call_ctr * 97u; }
uint8_t triada_nrf_jam_current_channel(const triada_nrf24_t* dev) { (void)dev; return 42; }
bool triada_nrf_blespam_start(triada_nrf24_t* dev, triada_nrf_blespam_mode_t mode) { (void)dev; (void)mode; return true; }
void triada_nrf_blespam_step(triada_nrf24_t* dev, uint32_t budget_us) { (void)dev; (void)budget_us; s_call_ctr++; }
void triada_nrf_blespam_stop(triada_nrf24_t* dev) { (void)dev; }
const char* triada_nrf_blespam_mode_name(triada_nrf_blespam_mode_t mode) { (void)mode; return "APPLE"; }
bool triada_nrf_sniff_start(triada_nrf24_t* dev) { (void)dev; return true; }
bool triada_nrf_sniff_poll(triada_nrf24_t* dev, triada_nrf_esb_packet_t* pkt, uint32_t budget_us) {
    (void)dev; (void)budget_us; s_call_ctr++;
    if((s_call_ctr % 5) != 0) return false;
    memset(pkt, 0, sizeof(*pkt));
    pkt->channel = (uint8_t)(2 + s_call_ctr % 83);
    pkt->length = 19;
    pkt->crc_ok = true;
    for(int i = 0; i < 5; i++) pkt->address[i] = (uint8_t)(0x10 + i + s_call_ctr);
    for(int i = 0; i < 19; i++) pkt->payload[i] = (uint8_t)(i * 3 + s_call_ctr);
    return true;
}
void triada_nrf_sniff_stop(triada_nrf24_t* dev) { (void)dev; }
bool triada_nrf_mj_scan_poll(triada_nrf24_t* dev, triada_nrf_mj_target_t* targets, size_t max, size_t* count, uint32_t budget_us) {
    (void)dev; (void)budget_us;
    s_call_ctr++;
    if(!targets || !count || *count >= max || (s_call_ctr % 11) != 0) return false;
    triada_nrf_mj_target_t* t = &targets[*count];
    memset(t, 0, sizeof(*t));
    t->address[0] = 0xCD; t->address[1] = 0xAB; t->address[4] = (uint8_t)*count;
    t->channel = (uint8_t)(2 + *count * 7);
    t->type = (uint8_t)(*count % 3);
    t->hits = (uint16_t)(1 + *count);
    (*count)++;
    return true;
}
const char* triada_nrf_mj_type_name(uint8_t type) {
    switch(type) { case 1: return "MS"; case 2: return "MS*"; case 3: return "LG"; default: return "?"; }
}
bool triada_nrf_mj_inject_text(triada_nrf24_t* dev, const triada_nrf_mj_target_t* target, const char* text) {
    (void)dev; (void)target; (void)text; return true;
}

bool triada_subghz_init(triada_subghz_t* dev, const triada_subghz_transport_t* t) {
    if(dev) memset(dev, 0, sizeof(*dev));
    (void)t; return true;
}
bool triada_subghz_esp_attach(triada_subghz_t* dev, int gdo0) { (void)dev; (void)gdo0; return true; }
bool triada_subghz_probe(triada_subghz_t* dev) { (void)dev; return true; }
bool triada_subghz_set_preset(triada_subghz_t* dev, triada_subghz_preset_t p) { (void)dev; (void)p; return true; }
bool triada_subghz_set_band(triada_subghz_t* dev, triada_subghz_band_t b) { (void)dev; (void)b; return true; }
uint32_t triada_subghz_band_center_hz(triada_subghz_band_t b) {
    static const uint32_t c[4] = {315000000u, 433920000u, 868300000u, 915000000u};
    return ((int)b >= 0 && (int)b < 4) ? c[b] : 433920000u;
}
void triada_subghz_band_range_hz(triada_subghz_band_t b, uint32_t* lo, uint32_t* hi) {
    uint32_t c = triada_subghz_band_center_hz(b);
    if(lo) *lo = c - 6000000u;
    if(hi) *hi = c + 6000000u;
}
const char* triada_subghz_band_name(triada_subghz_band_t b) {
    static const char* const n[4] = {"315 MHz", "433.92 MHz", "868.30 MHz", "915 MHz"};
    return ((int)b >= 0 && (int)b < 4) ? n[b] : "?";
}
size_t triada_subghz_spectrum_scan(triada_subghz_t* dev, uint32_t start_hz, uint32_t end_hz, uint32_t step_hz, int8_t* out, size_t max_points) {
    (void)dev; (void)end_hz; (void)step_hz;
    s_call_ctr++;
    for(size_t i = 0; i < max_points; i++) {
        int base = -95 + (int)((i * 13 + s_call_ctr) % 9);
        if(i > 18 && i < 24) base = -55 + (int)((i + s_call_ctr) % 6);
        out[i] = (int8_t)base;
    }
    (void)start_hz;
    return max_points;
}
bool triada_subghz_record_start(triada_subghz_t* dev, uint32_t freq_hz) { (void)dev; (void)freq_hz; s_call_ctr = 0; s_sg_poll_ctr = 0; return true; }
size_t triada_subghz_record_poll(triada_subghz_t* dev, uint16_t* out, size_t max, bool* overflow) {
    (void)dev;
    if(overflow) *overflow = false;
    if(!out || max == 0) return 0;
    s_sg_poll_ctr++;
    /* One 8-timing burst every 50 polls (~500 ms at the 10 ms poll cadence):
     * the quiet-gap timeout (420 ms) then finalizes each burst as a signal. */
    if((s_sg_poll_ctr % 50u) != 1u) return 0;
    size_t n = max < 16 ? max : 16;
    static const uint16_t pat[16] = {9000, 400, 1200, 400, 400, 1200, 400, 1200,
                                     9000, 400, 1200, 400, 400, 1200, 400, 1200};
    for(size_t i = 0; i < n; i++) out[i] = pat[i];
    return n;
}
void triada_subghz_record_stop(triada_subghz_t* dev) { (void)dev; }
bool triada_subghz_replay(triada_subghz_t* dev, const uint16_t* d, size_t count, uint32_t freq, uint8_t repeats) {
    (void)dev; (void)d; (void)count; (void)freq; (void)repeats; return true;
}
size_t triada_subghz_sub_serialize(const triada_subghz_signal_t* sig, char* out, size_t cap) {
    (void)sig;
    const char* sample = "Filetype: Flipper SubGhz RAW File\nVersion: 1\n";
    size_t n = strlen(sample);
    if(out && cap > n) { memcpy(out, sample, n + 1); }
    return n + 1 <= cap || out == NULL ? n : 0;
}
size_t triada_subghz_signal_build(const triada_subghz_signal_t* sig, uint16_t* out_us, size_t cap) {
    (void)sig;
    if(!out_us || cap < 4) return 0;
    out_us[0] = 1000; out_us[1] = 500; out_us[2] = 500; out_us[3] = 500;
    return 4;
}
bool triada_subghz_sub_parse(const char* text, size_t len, triada_subghz_signal_t* out) {
    (void)text; (void)len;
    if(!out) return false;
    memset(out, 0, sizeof(*out));
    snprintf(out->protocol, sizeof(out->protocol), "CAME");
    out->bit = 24; out->key = 0xABCDEF; out->te = 320; out->frequency = 433920000u; out->raw = false;
    return true;
}
void triada_subghz_analysis_init(triada_subghz_analysis_t* out) {
    if(!out) return;
    memset(out, 0, sizeof(*out));
    strcpy(out->protocol, "Unknown");
}
bool triada_subghz_analyze(const uint16_t* d, size_t count, uint8_t fl, triada_subghz_analysis_t* out) {
    (void)d; (void)count; (void)fl;
    if(!out) return false;
    triada_subghz_analysis_init(out);
    s_call_ctr++;
    /* Every other capture "is unknown" so the RAW fallback path is exercised. */
    if((s_call_ctr % 2) == 0) return false;
    out->valid = true; strcpy(out->protocol, "CAME"); out->key = 0xABCDEF; out->bit_count = 24;
    out->te_us = 320; out->repeats = 3; out->sync_ratio = 47; out->inverted = false; out->pulses = 50;
    return true;
}
bool triada_subghz_protocol_static(const char* name) {
    if(name == NULL) return false;
    return strcmp(name, "Princeton") == 0 || strcmp(name, "CAME") == 0 ||
           strcmp(name, "Nice FLO") == 0 || strcmp(name, "GateTX") == 0 ||
           strcmp(name, "Linear") == 0;
}
bool triada_subghz_brute_start(triada_subghz_t* dev, const triada_subghz_brute_cfg_t* cfg) { (void)dev; (void)cfg; s_call_ctr = 0; return true; }
bool triada_subghz_brute_step(triada_subghz_t* dev) { (void)dev; s_call_ctr++; return s_call_ctr < 50; }
void triada_subghz_brute_stop(triada_subghz_t* dev) { (void)dev; }
bool triada_subghz_brute_running(const triada_subghz_t* dev) { (void)dev; return s_call_ctr < 50; }
uint32_t triada_subghz_brute_tried(const triada_subghz_t* dev) { (void)dev; return s_call_ctr; }
uint32_t triada_subghz_brute_total(const triada_subghz_t* dev) { (void)dev; return 256; }
uint32_t triada_subghz_brute_current(const triada_subghz_t* dev) { (void)dev; return 0x1200 + s_call_ctr; }
void triada_subghz_diag(triada_subghz_t* dev, char* out, size_t cap) {
    (void)dev; if(out && cap) snprintf(out, cap, "CC1101 ver=0x14 part=0x00 freq=433920000Hz preset=Ook650 state=IDLE rssi=-45dBm");
}

bool triada_ir_rx_start(void) { return true; }
void triada_ir_rx_stop(void) {}
size_t triada_ir_rx_poll(uint16_t* out, size_t max, bool* overflow) {
    if(overflow) *overflow = false;
    if(!out || max < 8) return 0;
    s_call_ctr++;
    if((s_call_ctr % 4) != 0) return 0;
    static const uint16_t fas[8] = {9000, 4500, 560, 560, 560, 1690, 560, 560};
    memcpy(out, fas, sizeof(fas));
    return 8;
}
bool triada_ir_decode(const uint16_t* timings, size_t count, triada_ir_signal_t* out) {
    (void)timings; (void)count;
    if(!out) return false;
    memset(out, 0, sizeof(*out));
    snprintf(out->name, sizeof(out->name), "NEC tv power");
    out->type = TRIADA_IR_TYPE_PARSED;
    snprintf(out->protocol, sizeof(out->protocol), "NEC");
    out->address = 4; out->command = 8; out->frequency = 38000; out->duty_cycle = 0.33f;
    return true;
}
bool triada_ir_tx_send_signal(const triada_ir_signal_t* sig, uint8_t repeats) { (void)sig; (void)repeats; return true; }
triada_ir_protocol_t triada_ir_protocol_by_name(const char* name) { (void)name; return TRIADA_IR_PROTOCOL_NEC; }
uint8_t triada_ir_protocol_repeat_min(triada_ir_protocol_t p) { (void)p; return 1; }
size_t triada_ir_file_serialize(const triada_ir_signal_t* sigs, size_t count, char* out, size_t cap) {
    (void)sigs; (void)count;
    const char* sample = "Filetype: IR signals file\nVersion: 1\n";
    size_t n = strlen(sample);
    if(out && cap > n) memcpy(out, sample, n + 1);
    return n;
}
size_t triada_ir_file_parse_ex(const char* text, size_t len, triada_ir_signal_t* out, size_t max, size_t* skipped) {
    (void)text; (void)len;
    if(skipped) *skipped = 0;
    if(!out || max == 0) return 0;
    size_t n = max < 2 ? max : 2;
    for(size_t i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].name, sizeof(out[i].name), "button %u", (unsigned)i);
        snprintf(out[i].protocol, sizeof(out[i].protocol), "NEC");
        out[i].type = TRIADA_IR_TYPE_PARSED;
        out[i].address = 4; out[i].command = 8 + (uint32_t)i;
    }
    return n;
}
size_t triada_ir_file_parse(const char* text, size_t len, triada_ir_signal_t* out, size_t max) {
    return triada_ir_file_parse_ex(text, len, out, max, NULL);
}
void triada_ir_signal_free(triada_ir_signal_t* sig) { if(sig) { memset(sig, 0, sizeof(*sig)); } }

/* Universal remotes: tiny synthetic library so the smoke tour drives the
 * scan / brute-force screens. */
static const char k_stub_univ_lib[] =
    "Filetype: IR library file\n"
    "Version: 1\n"
    "#\n"
    "name: Power\ntype: parsed\nprotocol: NEC\naddress: 04 00 00 00\ncommand: 08 00 00 00\n"
    "#\n"
    "name: Power\ntype: parsed\nprotocol: NEC\naddress: 04 00 00 00\ncommand: 09 00 00 00\n"
    "#\n"
    "name: Mute\ntype: parsed\nprotocol: NEC\naddress: 04 00 00 00\ncommand: 0A 00 00 00\n"
    "#\n"
    "name: Power\ntype: parsed\nprotocol: NECext\naddress: 04 00 00 00\ncommand: 0B 00 00 00\n";
static const char* const k_stub_univ_tv_btns[] = {"Power", "Mute", "Fade"};
static const char* const k_stub_univ_audio_btns[] = {"Power"};
static const triada_ir_universal_category_t k_stub_univ_cats[] = {
    {"tv.ir", "TVs", 3, k_stub_univ_tv_btns},
    {"audio.ir", "Audio", 1, k_stub_univ_audio_btns},
};
size_t triada_ir_universal_count(void) { return sizeof(k_stub_univ_cats) / sizeof(k_stub_univ_cats[0]); }
const triada_ir_universal_category_t* triada_ir_universal_get(size_t index) {
    if(index >= triada_ir_universal_count()) return NULL;
    return &k_stub_univ_cats[index];
}
bool triada_ir_universal_asset(const char* file, const char** data, size_t* len) {
    if(!file || strcmp(file, "tv.ir") != 0) return false;
    if(data) *data = k_stub_univ_lib;
    if(len) *len = sizeof(k_stub_univ_lib) - 1;
    return true;
}
size_t triada_ir_lib_find(const char* text, size_t len, const char* name, size_t* offsets, size_t max) {
    if(!text || !name) return 0;
    size_t nlen = strlen(name), found = 0;
    for(size_t i = 0; i < len; ) {
        size_t line_end = i;
        while(line_end < len && text[line_end] != '\n') line_end++;
        if(line_end - i > 5 && memcmp(text + i, "name:", 5) == 0) {
            size_t s = i + 5, e = line_end;
            while(s < e && (text[s] == ' ' || text[s] == '\t')) s++;
            while(e > s && (text[e - 1] == ' ' || text[e - 1] == '\t' || text[e - 1] == '\r')) e--;
            if(e - s == nlen && memcmp(text + s, name, nlen) == 0) {
                if(offsets && found < max) offsets[found] = i;
                found++;
            }
        }
        i = line_end < len ? line_end + 1 : len;
    }
    return found;
}
bool triada_ir_lib_read(const char* text, size_t len, size_t offset, triada_ir_signal_t* out) {
    if(!text || !out || offset >= len) return false;
    memset(out, 0, sizeof(*out));
    out->type = TRIADA_IR_TYPE_PARSED;
    snprintf(out->protocol, sizeof(out->protocol), "NEC");
    out->address = 4;
    out->command = 8 + (uint32_t)(offset % 64);
    out->frequency = 38000;
    out->duty_cycle = 0.33f;
    size_t j = offset;
    while(j < len && text[j] != '\n' && j - offset < sizeof(out->name) - 1) {
        out->name[j - offset] = text[j];
        j++;
    }
    out->name[j - offset] = '\0';
    return true;
}

bool triada_ir_jammer_start(uint32_t carrier_hz, bool modulated) { (void)carrier_hz; (void)modulated; return true; }
void triada_ir_jammer_stop(void) {}

/* board layer */
uint32_t triada_board_millis(void) { return host_stub_millis; }
uint32_t triada_board_micros(void) { return host_stub_millis * 1000u; }
bool triada_board_sd_present(void) { return true; }
bool triada_board_sd_info(TriadaSdInfo* info) {
    if(!info) return false;
    info->present = true; info->total_mb = 29664; info->free_mb = 21480; return true;
}
void triada_board_spi_lock(void) {}
void triada_board_spi_unlock(void) {}
bool triada_board_nrf24_spi_txrx(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len) {
    (void)ctx; (void)tx; if(rx && len) memset(rx, 0, len); return true;
}
void triada_board_nrf24_ce(void* ctx, bool level) { (void)ctx; (void)level; }
bool triada_board_cc1101_spi_txrx(void* ctx, const uint8_t* tx, uint8_t* rx, size_t len) {
    (void)ctx; (void)tx; if(rx && len) memset(rx, 0, len); return true;
}
void triada_board_delay_us(void* ctx, uint32_t us) { (void)ctx; (void)us; }
size_t triada_weather_decode(const uint16_t* durations_us, size_t count, uint8_t first_level,
                             triada_weather_cb_t cb, void* ctx) {
    (void)durations_us; (void)first_level; (void)ctx;
    if(!cb || count < 8) return 0; /* receiver probe passes cb=NULL */
    static uint32_t ws_ctr;
    ws_ctr++;
    triada_weather_reading_t r;
    memset(&r, 0, sizeof(r));
    snprintf(r.protocol, sizeof(r.protocol), "Oregon2");
    r.data = 0x12345678ULL; r.bits = 32;
    r.has_id = true; r.id = 0x1D20;
    r.has_channel = true; r.channel = 1;
    r.has_battery_low = true; r.battery_low = (ws_ctr % 4u) == 0u;
    r.has_temp = true; r.temp_c = 21.4f + (float)(ws_ctr % 5u) * 0.1f;
    r.has_humidity = true; r.humidity_pct = (uint8_t)(48u + (ws_ctr % 3u));
    r.has_btn = true; r.btn = 0;
    cb(&r, ctx);
    return 1;
}
bool triada_subghz_read_rssi(triada_subghz_t* dev, int8_t* out_dbm) {
    (void)dev;
    s_call_ctr++;
    if(out_dbm) *out_dbm = (int8_t)((s_call_ctr % 5u) == 0u ? -55 : -95);
    return true;
}
bool triada_subghz_spec_configure(triada_subghz_t* dev, bool narrow_bw) { (void)dev; (void)narrow_bw; return true; }
bool triada_subghz_spec_measure(triada_subghz_t* dev, uint32_t freq_hz, int8_t* out_dbm, uint32_t* actual_hz, uint32_t settle_us) {
    (void)dev; (void)settle_us;
    s_call_ctr++;
    if(actual_hz) *actual_hz = freq_hz;
    if(out_dbm) {
        int base = -98 + (int)(((freq_hz / 1000u) + s_call_ctr) % 11u);
        if(((freq_hz / 1000u) % 64u) > 28u && ((freq_hz / 1000u) % 64u) < 36u) base = -52 + (int)((s_call_ctr % 5u));
        *out_dbm = (int8_t)base;
    }
    return true;
}
