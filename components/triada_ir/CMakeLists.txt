idf_component_register(
    SRCS "src/triada_ir_core.c"
         "src/triada_ir_esp.c"
         "src/triada_ir_assets.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_rmt esp_driver_gpio
)

# Universal remote databases (Momentum/Flipper .ir libraries) baked into flash.
foreach(ir_asset
        ac.ir
        audio.ir
        bluray_dvd.ir
        digital_sign.ir
        fans.ir
        leds.ir
        monitor.ir
        projectors.ir
        tv.ir)
    target_add_binary_data(${COMPONENT_LIB} "assets/${ir_asset}" BINARY)
endforeach()
