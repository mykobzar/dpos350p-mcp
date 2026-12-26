idf_component_register(SRCS "main.c" "upd_logic.c" "cfg_logic.c" "auth_logic.c"
                       INCLUDE_DIRS "."
                       EMBED_TXTFILES "index.html" "setup.html" "login.html"
                       PRIV_REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_http_server app_update esp_timer json
                                     esp_driver_gpio esp_driver_tsens esp_driver_ledc esp_driver_spi espcoredump spi_flash bootloader_support mbedtls)
# 0.13.5: esp_panic_handler wrapper — the pins to the scope are released before printing and writing the dump (main.c, "crashes").
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")
# 0.13.11 (T-042): the pins are released even earlier — on entry from vectors.S (exception and crash interrupt), before IDF code in flash.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=xt_unhandled_exception" "-Wl,--wrap=panicHandler")
# M0-A: the TMS and CS pull-ups enabled by the chip reset are removed already in the first mspi_init() call —
# esp_mspi_pin_init() (lines.c), before PSRAM init and check and before the IDF startup functions.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_mspi_pin_init")
# M0-B: Wi-Fi exception (S3 §9.3) — "apply" over HTTP when the processor does not answer. 1 (default) in every build, the published
# image included (project decision of 2026-12-25). idf.py -D UPD_WIFI_APPLY=0 builds the firmware without the exception.
if(NOT DEFINED UPD_WIFI_APPLY)
    set(UPD_WIFI_APPLY 1)
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE UPD_WIFI_APPLY=${UPD_WIFI_APPLY})
