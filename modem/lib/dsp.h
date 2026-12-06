/*
 * dcmodem - DSP primitives
 *
 * Portable C99, single-precision float. The RP2350 (Cortex-M33 FPU) and
 * ESP32-S3 both have hardware single-precision float, so float is used for
 * clarity in Milestone 1. Hot loops are isolated in dsp_* functions so they
 * can be swapped for Q15 SIMD versions (SMLAD / PIE) when V.34 needs it.
 */
#ifndef DCM_DSP_H
#define DCM_DSP_H

#include <stdint.h>
#include <stdbool.h>

#define DCM_FS 8000             /* line sample rate, Hz */

#ifndef DCM_PI
#define DCM_PI 3.14159265358979f
#endif

typedef struct { float re, im; } cf_t;

static inline cf_t cf_make(float re, float im) { cf_t c = { re, im }; return c; }
static inline cf_t cf_add(cf_t a, cf_t b) { return cf_make(a.re + b.re, a.im + b.im); }
static inline cf_t cf_sub(cf_t a, cf_t b) { return cf_make(a.re - b.re, a.im - b.im); }
static inline cf_t cf_mul(cf_t a, cf_t b) { return cf_make(a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re); }
static inline cf_t cf_mulconj(cf_t a, cf_t b) { return cf_make(a.re * b.re + a.im * b.im, a.im * b.re - a.re * b.im); } /* a * conj(b) */
static inline cf_t cf_scale(cf_t a, float s) { return cf_make(a.re * s, a.im * s); }
static inline float cf_pow(cf_t a) { return a.re * a.re + a.im * a.im; }

/* ---- Numerically controlled oscillator (32-bit phase accumulator) ---- */
void dsp_init(void);                     /* builds the sine table; idempotent */
float dsp_sin(uint32_t phase);           /* phase: 2^32 == 2*pi */
float dsp_cos(uint32_t phase);
static inline uint32_t dsp_hz_to_phase_inc(float hz) { return (uint32_t)(int64_t)(hz * (4294967296.0f / DCM_FS)); }
static inline uint32_t dsp_rad_to_phase(float rad) { return (uint32_t)(int32_t)(rad * (2147483648.0f / DCM_PI)); }

/* ---- Goertzel single-bin power detector ---- */
typedef struct { float coeff, s1, s2; } goertzel_t;
void goertzel_init(goertzel_t *g, float hz);
static inline void goertzel_update(goertzel_t *g, float x)
{
    float s0 = x + g->coeff * g->s1 - g->s2;
    g->s2 = g->s1;
    g->s1 = s0;
}
float goertzel_result(goertzel_t *g);    /* returns power and resets */

/* ---- Biquad (direct form I, float) ---- */
typedef struct { float b0, b1, b2, a1, a2, x1, x2, y1, y2; } biquad_t;
void biquad_bandpass(biquad_t *f, float hz, float q);
void biquad_lowpass(biquad_t *f, float hz, float q);
void biquad_highpass(biquad_t *f, float hz, float q);
static inline float biquad_run(biquad_t *f, float x)
{
    float y = f->b0 * x + f->b1 * f->x1 + f->b2 * f->x2 - f->a1 * f->y1 - f->a2 * f->y2;
    f->x2 = f->x1; f->x1 = x; f->y2 = f->y1; f->y1 = y;
    return y;
}

/* ---- Root raised cosine pulse ---- */
float dsp_rrc(float t_over_T, float beta);

/* ---- Helpers ---- */
static inline int16_t dsp_sat16(float x)
{
    if (x > 32767.0f) return 32767;
    if (x < -32768.0f) return -32768;
    return (int16_t)(x >= 0 ? x + 0.5f : x - 0.5f);
}
float dsp_db_to_amp(float dbfs);         /* sine amplitude (in int16 units) for a level in dBFS */
static inline int dsp_ms_to_samples(int ms) { return ms * (DCM_FS / 1000); }

#endif
