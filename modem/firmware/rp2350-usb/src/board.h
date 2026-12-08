/*
 * Pins of the USB modem build: an RP2350 on its own, plugged into a computer (DreamPi) or into
 * the ESP32-S3's USB host port (DC-PicoLink's USB modem port), with only a few parts between it
 * and the Dreamcast (docs/usb-modem.md).
 *
 * Chosen from the pins DC-PicoLink's zero-stack leaves free (sim/test_pinmap.c in the codec
 * build lists them), so the same wiring works when this RP2350 later replaces the stack's
 * RP2040 and also runs PicoLink's serial, W5500 and SD jobs. All four line pins are on the
 * board's edge. In the stack GP0/GP1/GP2 sit over the SuperMini's GPIO43/44/1 and GP27 over
 * GPIO11: never solder those positions through.
 *
 * Every pin is only named here; change them freely (the ADC input must be GP26-29).
 */
#ifndef DCM_USB_BOARD_H
#define DCM_USB_BOARD_H

/* Transmit audio: PWM at 240 kHz, two RC stages to the line. Any GPIO works (PWM channel A or B). */
#define PIN_PWM_OUT      2

/* Receive audio: the RP2350's ADC at 480 kHz. Must be an ADC pin: GP26..29 = ADC0..3
 * (GP27 is the only one PicoLink's zero-stack leaves free). */
#define PIN_ADC_IN       27

/* Loop-current detector (NPN across the 33 ohm sense resistor), low = Dreamcast off-hook */
#define PIN_HOOK         0
#define PIN_HOOK_ACTIVE_LOW 1

/* Optional loop-feed switch (MOSFET in the line's return), high = current on. -1 = not fitted. */
#define PIN_LINE_FEED    1

/* Optional: high while core 0 processes a block; its duty cycle is the DSP load. -1 = off. */
#define PIN_DSP_LOAD     17

/* Status LED: the RP2350-Zero's RGB LED, or a Pico 2's plain LED. */
#if defined(PICO_DEFAULT_WS2812_PIN)
#define PIN_LED_WS2812   PICO_DEFAULT_WS2812_PIN
#elif defined(PICO_DEFAULT_LED_PIN)
#define PIN_LED          PICO_DEFAULT_LED_PIN
#endif

/* USB identity: TinyUSB's test vendor ID with a product ID next to DC-PicoLink's cable (4DC5),
 * so the ESP32's USB host takes it as a modem and not as the cable. */
#define USB_VID          0xCAFE
#define USB_PID          0x4DC6

#endif
