idf_component_register(
    SRCS "hub.cpp" "credentials.cpp" "lamps.cpp" "store.cpp" "web.cpp"
    INCLUDE_DIRS "."
    REQUIRES esp_matter esp_matter_controller esp_matter_console openthread nvs_flash esp_timer
             esp_driver_usb_serial_jtag esp_wifi esp_netif esp_event esp_http_server esp_coex
    EMBED_TXTFILES "web/index.html"
    EMBED_FILES "web/icon.png")
target_compile_options(${COMPONENT_LIB} PRIVATE "-DCHIP_HAVE_CONFIG_H")
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/paa_cert/manifest.json")
    message(FATAL_ERROR "Run scripts/prepare-paa.py with the pinned CHIP checkout before building")
endif()
spiffs_create_partition_image(paa_cert ${CMAKE_SOURCE_DIR}/paa_cert FLASH_IN_PROJECT)
