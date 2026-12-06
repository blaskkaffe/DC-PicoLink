/*
 * Pin map for the modem MCU (Raspberry Pi Pico 2 / RP2350).
 *
 * These are a starting point for a breadboard build. When merging into the
 * PicoLink board, move them to whatever is free there; nothing else in the
 * firmware hard-codes a pin.
 */
#ifndef DCM_BOARD_H
#define DCM_BOARD_H

/* I2S from the codec. The codec is the clock master; the RP2350 is slave.
 * ADCDAT, BCLK and LRCLK must be consecutive GPIOs (PIO "in" pin base + 0..2). */
#define PIN_I2S_ADCDAT   10      /* codec ADC data  -> RP2350 */
#define PIN_I2S_BCLK     11      /* codec bit clock -> RP2350 */
#define PIN_I2S_LRCLK    12      /* codec frame clock -> RP2350 (8 kHz) */
#define PIN_I2S_DACDAT   13      /* RP2350 -> codec DAC data */

/* 12.000 MHz codec master clock straight from the crystal via CLK_GPOUT0. */
#define PIN_MCLK         21

/* Codec control (WM8731, I2C address 0x1A with CSB low) */
#define CODEC_I2C        i2c1
#define PIN_I2C_SDA      2
#define PIN_I2C_SCL      3

/* Line interface */
#define PIN_HOOK         14      /* loop-current detector (optocoupler), low = current flowing */
#define PIN_HOOK_ACTIVE_LOW 1
#define PIN_LINE_FEED    15      /* high = loop current on (drives the feed switch) */

/* Link to the ESP32-S3 */
#define LINK_UART        uart1
#define LINK_BAUD        921600
#define PIN_LINK_TX      4
#define PIN_LINK_RX      5
#define PIN_LINK_CTS     6       /* optional hardware flow control */
#define PIN_LINK_RTS     7
#define LINK_USE_FLOW_CONTROL 0

#define PIN_LED          25      /* Pico 2 on-board LED */
#define PIN_DSP_LOAD     16      /* high while core 0 is processing a block: duty cycle = DSP load */

#endif
