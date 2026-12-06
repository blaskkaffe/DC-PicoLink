#include "dsp.h"
#include <math.h>

#define SIN_BITS 10
#define SIN_SIZE (1 << SIN_BITS)
static float sin_tab[SIN_SIZE + 1];
static bool sin_ready;

void dsp_init(void)
{
    if (sin_ready) return;
    for (int i = 0; i <= SIN_SIZE; i++)
        sin_tab[i] = sinf(2.0f * DCM_PI * (float)i / SIN_SIZE);
    sin_ready = true;
}

float dsp_sin(uint32_t phase)
{
    uint32_t idx = phase >> (32 - SIN_BITS);
    float frac = (float)(phase & ((1u << (32 - SIN_BITS)) - 1)) * (1.0f / (float)(1u << (32 - SIN_BITS)));
    float a = sin_tab[idx];
    return a + (sin_tab[idx + 1] - a) * frac;
}

float dsp_cos(uint32_t phase) { return dsp_sin(phase + 0x40000000u); }

void goertzel_init(goertzel_t *g, float hz)
{
    g->coeff = 2.0f * cosf(2.0f * DCM_PI * hz / DCM_FS);
    g->s1 = g->s2 = 0;
}

float goertzel_result(goertzel_t *g)
{
    float p = g->s1 * g->s1 + g->s2 * g->s2 - g->coeff * g->s1 * g->s2;
    g->s1 = g->s2 = 0;
    return p;
}

static void biquad_set(biquad_t *f, float b0, float b1, float b2, float a0, float a1, float a2)
{
    f->b0 = b0 / a0; f->b1 = b1 / a0; f->b2 = b2 / a0;
    f->a1 = a1 / a0; f->a2 = a2 / a0;
    f->x1 = f->x2 = f->y1 = f->y2 = 0;
}

/* RBJ cookbook */
void biquad_bandpass(biquad_t *f, float hz, float q)
{
    float w = 2 * DCM_PI * hz / DCM_FS, al = sinf(w) / (2 * q), c = cosf(w);
    biquad_set(f, al, 0, -al, 1 + al, -2 * c, 1 - al);
}

void biquad_lowpass(biquad_t *f, float hz, float q)
{
    float w = 2 * DCM_PI * hz / DCM_FS, al = sinf(w) / (2 * q), c = cosf(w);
    biquad_set(f, (1 - c) / 2, 1 - c, (1 - c) / 2, 1 + al, -2 * c, 1 - al);
}

void biquad_highpass(biquad_t *f, float hz, float q)
{
    float w = 2 * DCM_PI * hz / DCM_FS, al = sinf(w) / (2 * q), c = cosf(w);
    biquad_set(f, (1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + al, -2 * c, 1 - al);
}

float dsp_rrc(float t, float b)
{
    if (fabsf(t) < 1e-6f)
        return 1.0f - b + 4.0f * b / DCM_PI;
    if (b > 0 && fabsf(fabsf(t) - 1.0f / (4.0f * b)) < 1e-6f) {
        return (b / sqrtf(2.0f)) * ((1 + 2 / DCM_PI) * sinf(DCM_PI / (4 * b)) +
                                    (1 - 2 / DCM_PI) * cosf(DCM_PI / (4 * b)));
    }
    float num = sinf(DCM_PI * t * (1 - b)) + 4 * b * t * cosf(DCM_PI * t * (1 + b));
    float den = DCM_PI * t * (1 - (4 * b * t) * (4 * b * t));
    return num / den;
}

float dsp_db_to_amp(float dbfs) { return 32767.0f * powf(10.0f, dbfs / 20.0f); }
