#include "channel.h"
#include <math.h>
#include <string.h>
#include <stdio.h>

static uint32_t xs(uint32_t *s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }

float channel_gauss(uint32_t *rng)
{
    float u1 = (xs(rng) + 1.0f) / 4294967297.0f, u2 = xs(rng) / 4294967296.0f;
    return sqrtf(-2.0f * logf(u1)) * cosf(2.0f * DCM_PI * u2);
}

void channel_init(channel_t *c, float atten_db, float snr_db, float ppm, int delay, uint32_t seed)
{
    memset(c, 0, sizeof(*c));
    c->gain = powf(10.0f, -atten_db / 20.0f);
    /* noise relative to a -10 dBFS signal at the receiver */
    float sig_rms = dsp_db_to_amp(-10.0f - atten_db) / sqrtf(2.0f);
    c->noise_rms = snr_db > 200 ? 0 : sig_rms * powf(10.0f, -snr_db / 20.0f);
    c->ppm = ppm;
    c->delay = delay;
    c->rng = seed ? seed : 1;
    biquad_highpass(&c->hp, 300.0f, 0.707f);
    biquad_lowpass(&c->lp, 3400.0f, 0.707f);
    biquad_lowpass(&c->lp2, 3400.0f, 0.707f);
    c->t = 0;
}

void channel_run(channel_t *c, const int16_t *in, float *out, int n)
{
    for (int i = 0; i < n; i++) {
        float x = biquad_run(&c->lp2, biquad_run(&c->lp, biquad_run(&c->hp, (float)in[i]))) * c->gain;
        c->buf[c->wpos] = x;
        c->wpos = (c->wpos + 1) & 65535;
        c->written++;
    }
    double step = 1.0 + c->ppm * 1e-6;
    for (int i = 0; i < n; i++) {
        double pos = c->t - c->delay;          /* absolute input index to read */
        float v = 0;
        /* 32-tap Blackman-windowed sinc interpolation. A cubic interpolator is
         * only good to about -25 dB near 3 kHz, which would make clock-offset
         * runs look like a 25 dB SNR line regardless of the noise setting. */
        if (c->written > 64 && pos + 17 >= c->written && !c->warned) {
            fprintf(stderr, "channel: read position overtook the write position (bulk delay too small for the clock offset)\n");
            c->warned = 1;
        }
        if (pos >= 16 && pos + 17 < c->written) {
            long ip = (long)floor(pos);
            float mu = (float)(pos - ip);
            for (int k = -15; k <= 16; k++) {
                float t = (float)k - mu;
                float sinc = fabsf(t) < 1e-6f ? 1.0f : sinf(DCM_PI * t) / (DCM_PI * t);
                float w = 0.42f + 0.5f * cosf(DCM_PI * t / 16.5f) + 0.08f * cosf(2.0f * DCM_PI * t / 16.5f);
                v += c->buf[(ip + k) & 65535] * sinc * w;
            }
        }
        out[i] = v + c->noise_rms * channel_gauss(&c->rng);
        c->t += step;
    }
}
