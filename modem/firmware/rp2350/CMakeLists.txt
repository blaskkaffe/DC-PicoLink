cmake_minimum_required(VERSION 3.13)

# Pico 2 (RP2350, Arm cores). For a Pico 2 W use PICO_BOARD=pico2_w.
set(PICO_BOARD pico2 CACHE STRING "Board type")
set(PICO_PLATFORM rp2350-arm-s CACHE STRING "Platform")

include(pico_sdk_import.cmake)
project(dcmodem_fw C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

set(DCM_LIB ${CMAKE_CURRENT_LIST_DIR}/../../lib)

add_executable(dcmodem_fw
    src/main.c
    src/audio.c
    src/codec_wm8731.c
    ${DCM_LIB}/dsp.c
    ${DCM_LIB}/tones.c
    ${DCM_LIB}/async.c
    ${DCM_LIB}/v22bis.c
    ${DCM_LIB}/v32bis.c
    ${DCM_LIB}/echo.c
    ${DCM_LIB}/fsk.c
    ${DCM_LIB}/v8.c
    ${DCM_LIB}/linectl.c
    ${DCM_LIB}/link.c
)
target_include_directories(dcmodem_fw PRIVATE src ${DCM_LIB})
pico_generate_pio_header(dcmodem_fw ${CMAKE_CURRENT_LIST_DIR}/src/i2s_duplex.pio)

# DSP code runs from RAM: no flash cache misses in the real-time loop.
pico_set_binary_type(dcmodem_fw copy_to_ram)
target_compile_options(dcmodem_fw PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

target_link_libraries(dcmodem_fw
    pico_stdlib
    pico_multicore
    hardware_pio
    hardware_dma
    hardware_i2c
    hardware_uart
    hardware_clocks
    hardware_watchdog
)

# The UART is the link to the ESP32-S3, so no stdio on it. USB stdio is off
# because it needs interrupts on core 0.
pico_enable_stdio_uart(dcmodem_fw 0)
pico_enable_stdio_usb(dcmodem_fw 0)
pico_add_extra_outputs(dcmodem_fw)
