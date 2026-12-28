idf_component_register(
    SRCS
        "src/triada_board.c"
        "src/triada_board_display.c"
        "src/triada_board_spi.c"
        "src/triada_board_input.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES triada_ui esp_lcd driver esp_adc fatfs sdmmc vfs esp_timer
)
