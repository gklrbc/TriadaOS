idf_component_register(
    SRCS "app_main.c"
    INCLUDE_DIRS "."
    REQUIRES triada_board triada_ui triada_apps triada_ir nvs_flash app_update
)
