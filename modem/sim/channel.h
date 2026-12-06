/* Simple line model for simulation: band limit, attenuation, AWGN, sample-clock offset, bulk delay. */
#ifndef DCM_CHANNEL_H
#define DCM_CHANNEL_H

#include "../lib/dsp.h"

typedef struct {
    float gain;           /* linear */
    float noise_rms;      /* int16 units */
    float ppm;            /* receiver clock relative to sender, parts per million */
    int delay;            /* bulk delay in samples */
    biquad_t hp, lp, lp2;
    float hist[4];
    double t;             /* fractional read position */
    float buf[1 << 16];
    int wpos;
    long written;
    uint32_t rng;
    int warned;
} channel_t;

void channel_init(channel_t *c, float atten_db, float snr_db_rel_m10dbfs, float ppm, int delay, uint32_t seed);
/* Push n input samples, produce n output samples (resampled for clock offset). */
void channel_run(channel_t *c, const int16_t *in, float *out, int n);
float channel_gauss(uint32_t *rng);

#endif
