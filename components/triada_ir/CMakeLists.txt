idf_component_register(
    SRCS "src/triada_ir_core.c"
         "src/triada_ir_esp.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_rmt esp_driver_gpio
)
