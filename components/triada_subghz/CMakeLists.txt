# triada_subghz - CC1101 Sub-GHz backend for TriadaOS.
#
# triada_subghz_core.c is pure C11 (no ESP-IDF headers) and is also compiled
# by the host tests in tests/triada_subghz. triada_subghz_esp.c owns the
# GDO0 pin (RMT TX/RX for raw OOK timing capture/transmit).
idf_component_register(
    SRCS "src/triada_subghz_core.c" "src/triada_subghz_protocols.c" "src/triada_weather.c" "src/triada_rawrec.c" "src/triada_binraw.c" "src/triada_subghz_esp.c"
    PRIV_INCLUDE_DIRS "src"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_rmt esp_driver_gpio
)
