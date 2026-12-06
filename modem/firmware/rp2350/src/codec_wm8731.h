/* WM8731 codec setup: I2S master, 16-bit, 8 kHz from a 12.000 MHz MCLK (USB mode). */
#ifndef DCM_CODEC_WM8731_H
#define DCM_CODEC_WM8731_H

#include <stdbool.h>

/* Returns false if the codec does not acknowledge on I2C. MCLK must already be running. */
bool codec_init(void);
/* Line input gain, -34.5..+12 dB in 1.5 dB steps (0 dB default). */
bool codec_set_input_gain_db(float db);

#endif
