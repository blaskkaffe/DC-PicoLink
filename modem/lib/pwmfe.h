/*
 * dcmodem - audio front end without a codec: PWM out, the RP2350's ADC in.
 *
 * Out: 8 kHz samples -> FIR interpolation x5 (40 kHz) -> linear x6 (240 kHz) -> second-order
 *      noise shaping -> PWM compare values 0..PWMFE_TOP. At 150 MHz a PWM period of 625 cycles
 *      is exactly 240 kHz, 30 PWM periods per 8 kHz sample. Two RC low-pass stages on the pin
 *      remove the carrier; the noise shaping moves the 9-bit PWM's quantisation noise above
 *      the voice band.
 * In:  ADC at 480 kHz (48 MHz / 100), 60 samples per 8 kHz sample -> CIC (3rd order, /30,
 *      nulls at every multiple of 16 kHz, so also at the PWM's 240 kHz) -> FIR /2 -> DC
 *      blocker -> int16.
 * Both clocks come from the same crystal, so the 8 kHz rates in and out never drift apart.
 *
 * Hardware-independent: the firmware and the simulations use this same code.
 */
#ifndef DCM_PWMFE_H
#define DCM_PWMFE_H

#include <stdint.h>

#define PWMFE_TOP   625     /* PWM period in clk_sys cycles at 150 MHz: 240 kHz */
#define PWMFE_OSR   30      /* PWM periods per 8 kHz sample */
#define ADCFE_OSR   60      /* ADC samples per 8 kHz sample (480 kHz) */

#define PWMFE_L1    5       /* FIR interpolation factor */
#define PWMFE_TAPS  12      /* taps per phase */

typedef struct {
    float h[PWMFE_L1][PWMFE_TAPS];  /* polyphase interpolation filter */
    float x[PWMFE_TAPS];            /* input history */
    float prev;                     /* last 40 kHz sample, for the linear stage */
    float e1, e2;                   /* noise shaper error history */
    float gain;                     /* int16 full scale -> PWM counts */
} pwm_mod_t;

/* full_scale: the fraction of the PWM range an int16 full-scale sample uses (0.95 leaves room
 * for the noise shaper). */
void pwm_mod_init(pwm_mod_t *m, float full_scale);
/* n input samples -> n * PWMFE_OSR compare values */
void pwm_mod_block(pwm_mod_t *m, const int16_t *in, int n, uint16_t *out);

#define ADCFE_TAPS  48

typedef struct {
    uint32_t i1, i2, i3;            /* CIC integrators (wrap-around arithmetic) */
    uint32_t c1, c2, c3;            /* CIC comb delays */
    int phase;                      /* ADC samples into the current CIC output */
    float h[ADCFE_TAPS];
    float x[ADCFE_TAPS];            /* 16 kHz history */
    int odd;                        /* 16 kHz samples: every second one makes an output */
    float dc;                       /* DC blocker state */
    int warm;                       /* outputs so far (the DC blocker starts at the first one) */
    float gain;                     /* ADC counts -> int16 */
} adc_dec_t;

/* gain: int16 units per ADC count (16 maps the ADC's +-2048 to +-32768). */
void adc_dec_init(adc_dec_t *d, float gain);
/* n_in ADC samples (12-bit, 0..4095) -> returns the number of 8 kHz samples written (n_in / 60
 * when n_in is a multiple of 60). */
int adc_dec_block(adc_dec_t *d, const uint16_t *in, int n_in, int16_t *out);

#endif
