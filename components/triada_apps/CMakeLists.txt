idf_component_register(
    SRCS
        "src/triada_apps.c"
        "src/app_wifi.c"
        "src/app_nrf24.c"
        "src/app_ble.c"
        "src/app_ir.c"
        "src/app_subghz.c"
        "src/app_files.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    PRIV_REQUIRES triada_ui triada_gfx triada_board triada_wifi triada_ble triada_nrf24 triada_ir triada_subghz
)
