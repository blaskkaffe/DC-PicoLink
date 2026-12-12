# DC-PicoLink ESP32 side (ESP32-S3-Zero): idf.py set-target esp32s3 && idf.py build
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# the version (esp_app_get_description()->version): the same string as the cable's, tools/version.sh
execute_process(COMMAND sh ${CMAKE_CURRENT_LIST_DIR}/../tools/version.sh
                OUTPUT_VARIABLE PROJECT_VER OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
# lwIP NAT port maps: DreamPi's game port list is 215 entries (portfwd.c); the default is 32
idf_build_set_property(COMPILE_DEFINITIONS "IP_PORTMAP_MAX=232" APPEND)
# VPN: routes pushed by the server (hooks/dcl_lwip_hooks.h, vpn_route in main/vpn.c)
idf_build_set_property(COMPILE_DEFINITIONS "ESP_IDF_LWIP_HOOK_FILENAME=\"dcl_lwip_hooks.h\"" APPEND)
idf_build_set_property(COMPILE_OPTIONS "-I${CMAKE_CURRENT_LIST_DIR}/hooks" APPEND)
project(dc_picolink_esp32)
