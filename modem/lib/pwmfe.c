#include "pwmfe.h"
#include <math.h>
#include <string.h>

#define PI_F 3.14159265358979f

static float bessel_i0(float x)
{
    float s = 1.0f, t = 1.0f;
    for (int k = 1; k < 25; k++) {
        t *= (x / (2.0f * (float)k)) * (x / (2.0f * (float)k));
        s += t;
    }
    return s;
}

/* Kaiser-windowed sinc low-pass, n taps, cutoff fc (fraction of the sample rate), DC gain g */
static void design_lowpass(float *h, int n, float fc, float beta, float g)
{
    float sum = 0.0f, mid = 0.5f * (float)(n - 1);
    for (int i = 0; i < n; i++) {
        float t = (float)i - mid;
        float s = t == 0.0f ? 2.0f * fc : sinf(2.0f * PI_F * fc * t) / (PI_F * t);
        float r = t / mid;
        float w = bessel_i0(beta * sqrtf(fmaxf(0.0f, 1.0f - r * r))) / bessel_i0(beta);
        h[i] = s * w;
        sum += h[i];
    }
    for (int i = 0; i < n; i++) h[i] *= g / sum;
}

/* ---------------- PWM out ---------------- */

void pwm_mod_init(pwm_mod_t *m, float full_scale)
{
    memset(m, 0, sizeof(*m));
    float proto[PWMFE_L1 * PWMFE_TAPS];
    /* at 40 kHz: pass 0..3.6 kHz, images from 4.6 kHz up */
    design_lowpass(proto, PWMFE_L1 * PWMFE_TAPS, 4000.0f / 40000.0f, 7.0f, (float)PWMFE_L1);
    for (int p = 0; p < PWMFE_L1; p++)
        for (int k = 0; k < PWMFE_TAPS; k++)
            m->h[p][k] = proto[k * PWMFE_L1 + p];
    m->gain = full_scale * 0.5f * (float)PWMFE_TOP / 32768.0f;
}

void pwm_mod_block(pwm_mod_t *m, const int16_t *in, int n, uint16_t *out)
{
    const float mid = 0.5f * (float)PWMFE_TOP;
    const int lin = PWMFE_OSR / PWMFE_L1;            /* 6 */
    for (int s = 0; s < n; s++) {
        memmove(m->x + 1, m->x, sizeof(float) * (PWMFE_TAPS - 1));
        m->x[0] = (float)in[s] * m->gain;
        for (int p = 0; p < PWMFE_L1; p++) {
            float y = 0.0f;
            for (int k = 0; k < PWMFE_TAPS; k++) y += m->h[p][k] * m->x[k];
            float step = (y - m->prev) * (1.0f / (float)lin);
            for (int j = 1; j <= lin; j++) {
                float v = m->prev + step * (float)j;
                /* second-order error feedback: noise transfer (1 - z^-1)^2 */
                float w = v + mid - 2.0f * m->e1 + m->e2;
                float q = floorf(w + 0.5f);
                if (q < 0.0f) q = 0.0f;
                if (q > (float)PWMFE_TOP) q = (float)PWMFE_TOP;
                float e = q - w;
                if (e > 2.0f) e = 2.0f;                /* clipped: keep the loop stable */
                if (e < -2.0f) e = -2.0f;
                m->e2 = m->e1;
                m->e1 = e;
                *out++ = (uint16_t)q;
            }
            m->prev = y;
        }
    }
}

/* ---------------- ADC in ---------------- */

#define CIC_R (ADCFE_OSR / 2)                         /* 30 */

void adc_dec_init(adc_dec_t *d, float gain)
{
    memset(d, 0, sizeof(*d));
    /* at 16 kHz: pass 0..3.6 kHz, stop from 4.4 kHz (aliases of the /2) */
    design_lowpass(d->h, ADCFE_TAPS, 3950.0f / 16000.0f, 6.0f, 1.0f);
    d->gain = gain / (float)(CIC_R * CIC_R * CIC_R);
}

int adc_dec_block(adc_dec_t *d, const uint16_t *in, int n_in, int16_t *out)
{
    int nout = 0;
    uint32_t i1 = d->i1, i2 = d->i2, i3 = d->i3;
    for (int k = 0; k < n_in; k++) {
        i1 += (uint32_t)(in[k] & 0x0FFFu);
        i2 += i1;
        i3 += i2;
        if (++d->phase < CIC_R) continue;
        d->phase = 0;
        uint32_t c1 = i3 - d->c1; d->c1 = i3;
        uint32_t c2 = c1 - d->c2; d->c2 = c1;
        uint32_t c3 = c2 - d->c3; d->c3 = c2;
        /* 16 kHz sample: R^3 * (mean ADC value), unsigned, fits easily */
        memmove(d->x + 1, d->x, sizeof(float) * (ADCFE_TAPS - 1));
        d->x[0] = (float)c3;
        if (!(d->odd ^= 1)) continue;
        float y = 0.0f;
        for (int j = 0; j < ADCFE_TAPS; j++) y += d->h[j] * d->x[j];
        y *= d->gain;
        /* DC blocker (the ADC sits at mid-rail): about 8 Hz */
        if (!d->warm) { d->dc = y; d->warm = 1; }
        d->dc += 0.0063f * (y - d->dc);
        float v = y - d->dc;
        if (v > 32767.0f) v = 32767.0f;
        if (v < -32768.0f) v = -32768.0f;
        out[nout++] = (int16_t)lrintf(v);
    }
    d->i1 = i1; d->i2 = i2; d->i3 = i3;
    return nout;
}
