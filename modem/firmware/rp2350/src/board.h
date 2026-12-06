/*
 * Pin map for the modem on a Waveshare RP2350-Zero: the same board and the same
 * stack as DC-PicoLink's zero-stack (RP2350-Zero in place of the RP2040-Zero,
 * ESP32-S3 SuperMini underneath), using only the pins PicoLink leaves free.
 *
 * PicoLink's zero-stack has (firmware/main.c, firmware/dcmode.h in the repo root):
 *   GP3-8   link to the ESP32 (SPI)      GP9-13  the Dreamcast
 *   GP14, 15, 26, 28  slot card (SPI1)   GP29    sense wire     GP16  RGB LED
 * Free on the Zero: GP0, GP1, GP2, GP27 on the edge, GP17-25 as pads underneath.
 * sim/test_pinmap.c checks this map against PicoLink's and the RP2350's pin functions.
 *
 * Nothing else in the firmware hard-codes a pin.
 */
#ifndef DCM_BOARD_H
#define DCM_BOARD_H

/* Link to the ESP32-S3: 921600 8N1 on two PIO state machines (no hardware UART
 * has RX on GP0). In the stack GP0 sits over the SuperMini's GPIO43 and GP1 over
 * GPIO44: both positions are soldered straight through. The ESP32 transmits on
 * GPIO43 (its ROM boot log also comes out there; the link's CRC drops it), so the
 * RP2350's pin on it is an input and nothing ever drives against it. */
#define LINK_PIO         pio2
#define LINK_BAUD        921600
#define PIN_LINK_RX      0       /* <- ESP32 GPIO43 (its TX) */
#define PIN_LINK_TX      1       /* -> ESP32 GPIO44 (its RX) */

/* Codec control (WM8731, I2C address 0x1A with CSB low): the two other free edge
 * pins. GP2 sits over ESP32 GPIO1 and GP27 over GPIO11: never join those positions. */
#define CODEC_I2C        i2c1
#define PIN_I2C_SDA      2       /* I2C1 SDA */
#define PIN_I2C_SCL      27      /* I2C1 SCL */

/* Everything else is on the pads under the Zero (GP17-25): solder thin wires to
 * them before stacking and lead them out at the side (docs/hardware.md). */

/* I2S from the codec. The codec is the clock master; the RP2350 is slave.
 * ADCDAT, BCLK and LRCLK must be consecutive GPIOs (PIO "in" pin base + 0..2). */
#define AUDIO_PIO        pio2
#define PIN_I2S_ADCDAT   17      /* codec ADC data  -> RP2350 */
#define PIN_I2S_BCLK     18      /* codec bit clock -> RP2350 */
#define PIN_I2S_LRCLK    19      /* codec frame clock -> RP2350 (8 kHz) */
#define PIN_I2S_DACDAT   20      /* RP2350 -> codec DAC data */

/* 12.000 MHz codec master clock straight from the crystal via CLK_GPOUT0
 * (GPOUT0 is on GP13 or GP21; GP13 is the Dreamcast's). */
#define PIN_MCLK         21

/* Line interface */
#define PIN_HOOK         22      /* loop-current detector (optocoupler), low = current flowing */
#define PIN_HOOK_ACTIVE_LOW 1
#define PIN_LINE_FEED    23      /* high = loop current on (drives the feed switch) */

#define PIN_DSP_LOAD     24      /* high while core 0 is processing a block: duty cycle = DSP load */
/* GP25 is the one pin left free. */

/* The Zero's RGB LED (WS2812), the same one PicoLink uses. */
#define PIN_LED_WS2812   16

#endif
