cmake_minimum_required(VERSION 3.13)

# Any RP2350 board: a Waveshare RP2350-Zero by default (-DPICO_BOARD=pico2 for a Pico 2).
# Pins are in src/board.h.
set(PICO_BOARD waveshare_rp2350_zero CACHE STRING "Board type")
set(PICO_PLATFORM rp2350-arm-s CACHE STRING "Platform")

include(pico_sdk_import.cmake)
project(dcmodem_usb C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

set(DCM_LIB ${CMAKE_CURRENT_LIST_DIR}/../../lib)

add_executable(dcmodem_usb
    src/main.c
    src/usb_descriptors.c
    ${DCM_LIB}/dsp.c
    ${DCM_LIB}/tones.c
    ${DCM_LIB}/async.c
    ${DCM_LIB}/v22bis.c
    ${DCM_LIB}/v32bis.c
    ${DCM_LIB}/echo.c
    ${DCM_LIB}/fsk.c
    ${DCM_LIB}/v8.c
    ${DCM_LIB}/v34_info.c
    ${DCM_LIB}/v34_data.c
    ${DCM_LIB}/v34.c
    ${DCM_LIB}/linectl.c
    ${DCM_LIB}/pwmfe.c
    ${DCM_LIB}/atmodem.c
)
target_include_directories(dcmodem_usb PRIVATE src ${DCM_LIB})

# Everything runs from RAM: no flash cache misses in the real-time loop.
pico_set_binary_type(dcmodem_usb copy_to_ram)
target_compile_options(dcmodem_usb PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

target_link_libraries(dcmodem_usb
    pico_stdlib
    pico_multicore
    pico_unique_id
    hardware_pwm
    hardware_adc
    hardware_dma
    hardware_clocks
    hardware_watchdog
    tinyusb_device
)

# USB is the modem's own serial port (TinyUSB, on core 1); no stdio.
pico_enable_stdio_uart(dcmodem_usb 0)
pico_enable_stdio_usb(dcmodem_usb 0)
pico_add_extra_outputs(dcmodem_usb)
