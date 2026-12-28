/* TriadaOS application screen registry.  Each app screen is a self-contained
 * TriadaScreen; removing or swapping an app only touches this file. */

#include "triada_apps.h"
#include "apps_internal.h"

int apps_rows(TriadaUi* ui) {
    int r = ui ? (int)ui->settings.list_rows : 7;
    if(r < 4) r = 4;
    if(r > 8) r = 8;
    return r;
}

void triada_apps_register(void) {
    triada_ui_register_app(TRIADA_APP_SUBGHZ, app_subghz_screen);
    triada_ui_register_app(TRIADA_APP_WIFI, app_wifi_screen);
    triada_ui_register_app(TRIADA_APP_NRF24, app_nrf24_screen);
    triada_ui_register_app(TRIADA_APP_BLE, app_ble_screen);
    triada_ui_register_app(TRIADA_APP_IR, app_ir_screen);
    triada_ui_register_app(TRIADA_APP_FILES, app_files_screen);
}
