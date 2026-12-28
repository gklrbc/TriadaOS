#pragma once

#include "triada_ui_internal.h"

#ifdef __cplusplus
extern "C" {
#endif

int apps_rows(TriadaUi* ui);

TriadaScreen* app_wifi_screen(void);
TriadaScreen* app_nrf24_screen(void);
TriadaScreen* app_ble_screen(void);
TriadaScreen* app_ir_screen(void);
TriadaScreen* app_subghz_screen(void);
TriadaScreen* app_files_screen(void);

#ifdef __cplusplus
}
#endif
