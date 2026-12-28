idf_component_register(
    SRCS "src/triada_ble_core.c"
         "src/triada_ble_esp.c"
    INCLUDE_DIRS "include"
    REQUIRES bt
)
