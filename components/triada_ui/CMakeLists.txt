idf_component_register(
    SRCS
        "src/triada_ui_core.c"
        "src/triada_ui_list.c"
        "src/triada_ui_theme.c"
        "src/triada_ui_apps.c"
        "src/scr_desktop.c"
        "src/scr_menu.c"
        "src/scr_system.c"
        "src/scr_selftest.c"
    INCLUDE_DIRS "include"
    REQUIRES triada_gfx
)
