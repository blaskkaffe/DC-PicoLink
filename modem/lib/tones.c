#include "tones.h"
#include <string.h>

void tonegen_init(tonegen_t *t, float hz1, float hz2, float dbfs_each, int on_ms, int off_ms)
{
    dsp_init();
    memset(t, 0, sizeof(*t));
    t->inc1 = dsp_hz_to_phase_inc(hz1);
    t->inc2 = dsp_hz_to_phase_inc(hz2);
    t->amp1 = hz1 > 0 ? dsp_db_to_amp(dbfs_each) : 0;
    t->amp2 = hz2 > 0 ? dsp_db_to_amp(dbfs_each) : 0;
    t->on_samples = dsp_ms_to_samples(on_ms);
    t->off_samples = dsp_ms_to_samples(off_ms);
}

float tonegen_next(tonegen_t *t)
{
    float y = 0;
    bool on = true;
    if (t->on_samples > 0) {
        on = t->pos < t->on_samples;
        if (++t->pos >= t->on_samples + t->off_samples) t->pos = 0;
    }
    if (on) y = t->amp1 * dsp_sin(t->ph1) + t->amp2 * dsp_sin(t->ph2);
    t->ph1 += t->inc1;
    t->ph2 += t->inc2;
    return y;
}

void anstone_init(anstone_t *a, float dbfs, bool phase_reversals)
{
    dsp_init();
    memset(a, 0, sizeof(*a));
    a->inc = dsp_hz_to_phase_inc(2100.0f);
    a->amp = dsp_db_to_amp(dbfs);
    a->reversal_samples = phase_reversals ? dsp_ms_to_samples(450) : 0;
}

float anstone_next(anstone_t *a)
{
    if (a->reversal_samples && ++a->pos >= a->reversal_samples) {
        a->pos = 0;
        a->ph += 0x80000000u;
    }
    float y = a->amp * dsp_sin(a->ph);
    a->ph += a->inc;
    return y;
}

void tonegen_dialtone(tonegen_t *t, dialtone_region_t region, float dbfs_each)
{
    switch (region) {
    case DIALTONE_EU: tonegen_init(t, 425, 0, dbfs_each, 0, 0); break;
    case DIALTONE_JP: tonegen_init(t, 400, 0, dbfs_each, 0, 0); break;
    case DIALTONE_UK: tonegen_init(t, 350, 450, dbfs_each, 0, 0); break;
    default:          tonegen_init(t, 350, 440, dbfs_each, 0, 0); break;
    }
}

void tonegen_ringback(tonegen_t *t, dialtone_region_t region, float dbfs_each)
{
    switch (region) {
    case DIALTONE_EU: tonegen_init(t, 425, 0, dbfs_each, 1000, 4000); break;
    case DIALTONE_JP: tonegen_init(t, 400, 0, dbfs_each, 1000, 2000); break;
    case DIALTONE_UK: tonegen_init(t, 400, 450, dbfs_each, 400, 200); break;
    default:          tonegen_init(t, 440, 480, dbfs_each, 2000, 4000); break;
    }
}

/* ---------------- DTMF ---------------- */
static const float dtmf_row_hz[4] = { 697, 770, 852, 941 };
static const float dtmf_col_hz[4] = { 1209, 1336, 1477, 1633 };
static const char dtmf_keys[4][4] = {
    { '1', '2', '3', 'A' }, { '4', '5', '6', 'B' }, { '7', '8', '9', 'C' }, { '*', '0', '#', 'D' }
};
#define DTMF_BLOCK 205

void dtmf_rx_init(dtmf_rx_t *d)
{
    memset(d, 0, sizeof(*d));
    for (int i = 0; i < 4; i++) {
        goertzel_init(&d->row[i], dtmf_row_hz[i]);
        goertzel_init(&d->col[i], dtmf_col_hz[i]);
    }
}

static char dtmf_classify(dtmf_rx_t *d)
{
    float rp[4], cp[4];
    int ri = 0, ci = 0;
    for (int i = 0; i < 4; i++) {
        rp[i] = goertzel_result(&d->row[i]);
        cp[i] = goertzel_result(&d->col[i]);
        if (rp[i] > rp[ri]) ri = i;
        if (cp[i] > cp[ci]) ci = i;
    }
    float energy = d->energy;
    d->energy = 0;
    /* Goertzel power for a sine of amplitude A over N samples is ~ (A*N/2)^2.
     * Block energy sum(x^2) for the same sine is A^2*N/2. Normalise so a pure
     * tone gives ratio ~1. */
    const float norm = 2.0f / DTMF_BLOCK;
    float r = rp[ri] * norm, c = cp[ci] * norm;
    if (energy < 1000.0f * DTMF_BLOCK) return 0;                /* about -45 dBFS */
    if ((r + c) < 0.6f * energy) return 0;                      /* both tones must dominate */
    if (r > 6.3f * c || c > 6.3f * r) return 0;                 /* twist limit, ~8 dB */
    for (int i = 0; i < 4; i++) {                               /* reject if another row/col is close */
        if (i != ri && rp[i] * norm > 0.16f * r) return 0;
        if (i != ci && cp[i] * norm > 0.16f * c) return 0;
    }
    return dtmf_keys[ri][ci];
}

char dtmf_rx_sample(dtmf_rx_t *d, float x)
{
    for (int i = 0; i < 4; i++) {
        goertzel_update(&d->row[i], x);
        goertzel_update(&d->col[i], x);
    }
    d->energy += x * x;
    if (++d->n < DTMF_BLOCK) return 0;
    d->n = 0;

    char k = dtmf_classify(d);
    char out = 0;
    if (k && k == d->last_block) {
        if (++d->same_count == 1 && d->current == 0) {          /* two consecutive blocks: ~40 ms */
            d->current = k;
            out = k;
        }
    } else {
        d->same_count = 0;
    }
    if (!k) {
        if (++d->gap_count >= 1) d->current = 0;                /* release after one silent block */
    } else {
        d->gap_count = 0;
    }
    d->last_block = k;
    return out;
}

void tonegen_dtmf(tonegen_t *t, char digit, float dbfs_each)
{
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            if (dtmf_keys[r][c] == digit) {
                tonegen_init(t, dtmf_row_hz[r], dtmf_col_hz[c], dbfs_each, 0, 0);
                return;
            }
    tonegen_init(t, 0, 0, -100, 0, 0);
}

void tonedet_init(tonedet_t *d, float hz, int block_samples)
{
    memset(d, 0, sizeof(*d));
    goertzel_init(&d->g, hz);
    d->block = block_samples;
}

int tonedet_sample(tonedet_t *d, float x, float min_ratio, float min_level)
{
    goertzel_update(&d->g, x);
    d->energy += x * x;
    if (++d->n < d->block) return d->hits;
    float p = goertzel_result(&d->g) * 2.0f / d->block;
    float e = d->energy;
    d->energy = 0;
    d->n = 0;
    if (e > min_level * min_level * d->block * 0.5f && p > min_ratio * e) d->hits++;
    else d->hits = 0;
    return d->hits;
}
