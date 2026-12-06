/*
 * WM8731 register setup. Register values follow the WM8731 datasheet; they are
 * listed in docs/spec-verify.md so they can be checked against your codec
 * board's datasheet revision before first power-up.
 */
#include "codec_wm8731.h"
#include "board.h"
#include "hardware/i2c.h"
#include "hardware/gpio.h"
#include "pico/time.h"

#define WM8731_ADDR 0x1A

enum {
    R_LLINEIN = 0x00, R_RLINEIN = 0x01, R_LHPOUT = 0x02, R_RHPOUT = 0x03,
    R_ANALOG = 0x04, R_DIGITAL = 0x05, R_POWER = 0x06, R_FORMAT = 0x07,
    R_SAMPLING = 0x08, R_ACTIVE = 0x09, R_RESET = 0x0F,
};

static bool wr(uint8_t reg, uint16_t val)
{
    uint8_t b[2] = { (uint8_t)((reg << 1) | ((val >> 8) & 1)), (uint8_t)val };
    return i2c_write_blocking(CODEC_I2C, WM8731_ADDR, b, 2, false) == 2;
}

bool codec_set_input_gain_db(float db)
{
    /* LINVOL: 0x17 = 0 dB, 1.5 dB per step, 0x00..0x1F */
    int v = 0x17 + (int)(db / 1.5f + (db >= 0 ? 0.5f : -0.5f));
    if (v < 0) v = 0;
    if (v > 0x1F) v = 0x1F;
    return wr(R_LLINEIN, (uint16_t)v) && wr(R_RLINEIN, (uint16_t)v);
}

bool codec_init(void)
{
    i2c_init(CODEC_I2C, 100 * 1000);
    gpio_set_function(PIN_I2C_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIN_I2C_SCL, GPIO_FUNC_I2C);
    gpio_pull_up(PIN_I2C_SDA);
    gpio_pull_up(PIN_I2C_SCL);

    if (!wr(R_RESET, 0x000)) return false;
    sleep_ms(5);
    bool ok = true;
    ok &= wr(R_POWER,    0x072);   /* everything on except mic input, oscillator, CLKOUT; outputs off until active */
    ok &= wr(R_LLINEIN,  0x017);   /* line in 0 dB, unmuted */
    ok &= wr(R_RLINEIN,  0x017);
    ok &= wr(R_LHPOUT,   0x079);   /* headphone 0 dB (not used; LOUT is fixed level) */
    ok &= wr(R_RHPOUT,   0x079);
    ok &= wr(R_ANALOG,   0x012);   /* DAC selected to output, line input to ADC, mic muted, no bypass */
    ok &= wr(R_DIGITAL,  0x000);   /* ADC high-pass on, no de-emphasis, DAC unmuted */
    ok &= wr(R_FORMAT,   0x042);   /* master mode, 16-bit, I2S format */
    ok &= wr(R_SAMPLING, 0x00D);   /* USB mode (12 MHz MCLK), BOSR=0, SR=0011: 8 kHz ADC and DAC */
    ok &= wr(R_ACTIVE,   0x001);   /* activate the digital interface */
    sleep_ms(1);
    ok &= wr(R_POWER,    0x062);   /* outputs on */
    return ok;
}
