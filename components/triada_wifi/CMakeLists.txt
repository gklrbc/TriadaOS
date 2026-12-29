idf_component_register(
    SRCS "src/triada_wifi_core.c" "src/triada_wifi_esp.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_wifi esp_netif nvs_flash lwip esp_event esp_timer
)
