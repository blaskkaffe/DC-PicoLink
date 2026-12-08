#include "line_model.h"
#include <math.h>
#include <string.h>

void lm_init(line_model_t *m, float snr_db, float ppm)
{
    memset(m, 0, sizeof *m);
    pwm_mod_init(&m->pm, 0.95f);
    adc_dec_init(&m->ad, 16.0f);
    m->rc_a = 1.0f - expf(-2.0f * 3.14159265f * 15400.0f / 240000.0f);
    m->rc1 = m->rc2 = m->hp = 1.65f;
    channel_init(&m->up, 1, snr_db, ppm, 60, 7);
    channel_init(&m->down, 1, snr_db, -ppm, 60, 9);
    m->rng = 11;
    m->far_echo = powf(10.0f, -10.0f / 20.0f);
}

void lm_run(line_model_t *m, const int16_t *our_tx, const int16_t *far_tx, int16_t *our_rx, int16_t *far_rx)
{
    static uint16_t duty[LM_BLK * PWMFE_OSR], adc[LM_BLK * ADCFE_OSR];
    static float vac[LM_BLK * PWMFE_OSR];
    float fu[LM_BLK], fd[LM_BLK];
    int16_t to_far[LM_BLK];
    pwm_mod_block(&m->pm, our_tx, LM_BLK, duty);
    for (int i = 0; i < LM_BLK * PWMFE_OSR; i++) {
        float v = duty[i] * (3.3f / PWMFE_TOP);
        m->rc1 += m->rc_a * (v - m->rc1);
        m->rc2 += m->rc_a * (m->rc1 - m->rc2);
        m->hp += 0.0002f * (m->rc2 - m->hp);
        vac[i] = m->rc2 - m->hp;
    }
    channel_run(&m->up, far_tx, fu, LM_BLK);
    for (int s = 0; s < LM_BLK; s++) {
        float a = m->last_up, b = fu[s] / 32767.0f;
        for (int j = 0; j < ADCFE_OSR; j++) {
            float vfar = a + (b - a) * (float)(j + 1) / (float)ADCFE_OSR;
            float node = 0.39f * vac[s * PWMFE_OSR + j / 2] + 0.61f * vfar;
            float lvl = 0.69f * node * (4096.0f / 3.3f);
            if (fabsf(lvl) > m->adc_peak) m->adc_peak = fabsf(lvl);
            int q = (int)floorf(2048.0f + lvl + 2.0f * channel_gauss(&m->rng) + 0.5f);
            adc[s * ADCFE_OSR + j] = (uint16_t)(q < 0 ? 0 : q > 4095 ? 4095 : q);
        }
        m->last_up = b;
    }
    adc_dec_block(&m->ad, adc, LM_BLK * ADCFE_OSR, our_rx);
    for (int s = 0; s < LM_BLK; s++) {
        float acc = 0;
        for (int j = 0; j < PWMFE_OSR; j++) acc += vac[s * PWMFE_OSR + j];
        to_far[s] = dsp_sat16(0.39f * acc / PWMFE_OSR * 32767.0f);
    }
    channel_run(&m->down, to_far, fd, LM_BLK);
    for (int i = 0; i < LM_BLK; i++) far_rx[i] = dsp_sat16(fd[i] + m->far_echo * far_tx[i]);
}
