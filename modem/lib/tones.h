/* dcmodem - call-progress tones, answer tone, DTMF */
#ifndef DCM_TONES_H
#define DCM_TONES_H

#include "dsp.h"

/* Dual-tone generator with optional on/off cadence (0 = continuous). */
typedef struct {
    uint32_t ph1, ph2, inc1, inc2;
    float amp1, amp2;
    int on_samples, off_samples, pos;
} tonegen_t;

void tonegen_init(tonegen_t *t, float hz1, float hz2, float dbfs_each, int on_ms, int off_ms);
float tonegen_next(tonegen_t *t);

/* Answer tone (V.25 ANS): 2100 Hz, optional 180-degree phase reversal every 450 ms. */
typedef struct {
    uint32_t ph, inc;
    float amp;
    int pos, reversal_samples;
} anstone_t;

void anstone_init(anstone_t *a, float dbfs, bool phase_reversals);
float anstone_next(anstone_t *a);

/* Common dial tones */
typedef enum { DIALTONE_US = 0, DIALTONE_EU, DIALTONE_JP, DIALTONE_UK } dialtone_region_t;
void tonegen_dialtone(tonegen_t *t, dialtone_region_t region, float dbfs_each);
void tonegen_ringback(tonegen_t *t, dialtone_region_t region, float dbfs_each);

/* DTMF detector: 205-sample Goertzel blocks (25.6 ms). */
typedef struct {
    goertzel_t row[4], col[4];
    int n;
    float energy;
    char last_block, current;   /* debouncing */
    int same_count, gap_count;
} dtmf_rx_t;

void dtmf_rx_init(dtmf_rx_t *d);
/* Feed one sample. Returns a digit character when a new key press is confirmed, else 0. */
char dtmf_rx_sample(dtmf_rx_t *d, float x);

/* DTMF generator (used by the simulator's fake Dreamcast). */
void tonegen_dtmf(tonegen_t *t, char digit, float dbfs_each);

/* Narrow-band tone presence detector (block Goertzel). */
typedef struct {
    goertzel_t g;
    int n, block;
    float energy;
    int hits;
} tonedet_t;

void tonedet_init(tonedet_t *d, float hz, int block_samples);
/* Returns number of consecutive blocks where the tone dominated (ratio of tone/total power). */
int tonedet_sample(tonedet_t *d, float x, float min_ratio, float min_level);

#endif
