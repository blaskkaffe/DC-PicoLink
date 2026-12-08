/* The USB modem build's analog side, for the simulations: PWM out -> two RC stages -> coupling
 * capacitor -> line (our ~940 ohm source against the Dreamcast's 600 ohm, no hybrid) -> ADC
 * (x0.69 divider, mid-rail, 12 bits, 2 LSB rms noise at 480 kHz) -> decimator. The far end
 * (fake Dreamcast or reference modem) is reached through two 8 kHz channel models. */
#ifndef DCM_LINE_MODEL_H
#define DCM_LINE_MODEL_H
#include "../lib/pwmfe.h"
#include "channel.h"

#define LM_BLK 40

typedef struct {
    pwm_mod_t pm;
    adc_dec_t ad;
    float rc_a, rc1, rc2, hp;
    channel_t up, down;
    uint32_t rng;
    float last_up;
    float adc_peak;
    float far_echo;            /* the far modem's own echo (its hybrid), linear */
} line_model_t;

void lm_init(line_model_t *m, float snr_db, float ppm);
/* One 5 ms block: our tx (8 kHz) and the far end's tx in; our rx and the far end's rx out. */
void lm_run(line_model_t *m, const int16_t *our_tx, const int16_t *far_tx, int16_t *our_rx, int16_t *far_rx);
#endif
