idf_component_register(
    SRCS
        "app_main.c"
        "display.c"
        "input.c"
        "camera.c"
        "world.c"
        "renderer.c"
        "greedy_meshing.c"
        "simd_test.c"
        "simd_routines.S"
        "pie_fill_span16.S"
    INCLUDE_DIRS "."
    REQUIRES
        esp_driver_spi
        esp_driver_gpio
        esp_driver_uart
        log
        freertos
        heap
        esp_timer
    PRIV_REQUIRES
        esp_driver_usb_serial_jtag
)

# Disable LTO for simd_test.c to avoid indirect call codegen issues
set_source_files_properties(simd_test.c PROPERTIES COMPILE_FLAGS "-fno-lto")
