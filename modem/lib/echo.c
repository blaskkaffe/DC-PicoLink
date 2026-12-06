#include "echo.h"
#include <string.h>
#include <math.h>

void ec_init(echo_t *e, int bulk)
{
    memset(e, 0, sizeof(*e));
    if (bulk < 0) bulk = 0;
    if (bulk > EC_MAX_BULK) bulk = EC_MAX_BULK;
    e->bulk = bulk;
}

/* Newest sample is x[pos] (and x[pos + EC_HIST]); x[pos + k] is k samples old. */
float ec_process(echo_t *e, float tx, float rx)
{
    e->pos = (e->pos == 0) ? EC_HIST - 1 : e->pos - 1;
    e->x[e->pos] = tx;
    e->x[e->pos + EC_HIST] = tx;

    const float *w = &e->x[e->pos + e->bulk];          /* window: w[0] newest relevant sample */
    /* Running energy of the window: add the sample entering, drop the one
     * leaving. Float rounding makes this drift over millions of samples (the
     * terms are up to 1e9), which would corrupt the NLMS step once our signal
     * goes quiet, so it is recomputed exactly every EC_TAPS samples. */
    if (++e->xpow_refresh >= EC_TAPS) {
        e->xpow_refresh = 0;
        float sum = 0;
        for (int i = 0; i < EC_TAPS; i++) sum += w[i] * w[i];
        e->xpow = sum;
    } else {
        float in = w[0], out = w[EC_TAPS];
        e->xpow += in * in - out * out;
        if (e->xpow < 0) e->xpow = 0;
    }

    float y = 0;
    for (int i = 0; i < EC_TAPS; i++) y += e->h[i] * w[i];
    float err = rx - y;

    if (e->mu > 0) {
        float g = e->mu * err / (e->xpow + 1e4f);
        for (int i = 0; i < EC_TAPS; i++) e->h[i] += g * w[i];
    }
    if (e->est_on) {
        const float *v = &e->x[e->pos];
        for (int k = 0; k < EC_XC_LAGS; k++) e->xc[k] += rx * v[k];
        e->est_n++;
    }
    e->erle_in += (rx * rx - e->erle_in) * (1.0f / 1024.0f);
    e->erle_out += (err * err - e->erle_out) * (1.0f / 1024.0f);
    return err;
}

void ec_delay_start(echo_t *e)
{
    memset(e->xc, 0, sizeof(e->xc));
    e->est_n = 0;
    e->est_on = true;
}

int ec_delay_finish(echo_t *e)
{
    e->est_on = false;
    int best = 0;
    float bv = 0, sum = 0;
    for (int k = 0; k < EC_XC_LAGS; k++) {
        float v = fabsf(e->xc[k]);
        sum += v;
        if (v > bv) { bv = v; best = k; }
    }
    float mean = sum / EC_XC_LAGS;
    if (e->est_n < 1000 || bv < 6.0f * mean) return -1;   /* no clear echo path */
    /* start the FIR a few taps before the main peak to catch the response's onset */
    int bulk = best - 8;
    if (bulk < 0) bulk = 0;
    if (bulk > EC_MAX_BULK - EC_TAPS) bulk = EC_MAX_BULK - EC_TAPS;
    if (bulk != e->bulk) {
        e->bulk = bulk;
        memset(e->h, 0, sizeof(e->h));
        /* recompute window energy for the new position */
        const float *w = &e->x[e->pos + e->bulk];
        e->xpow = 0;
        for (int i = 0; i < EC_TAPS; i++) e->xpow += w[i] * w[i];
    }
    return bulk;
}

float ec_erle_db(const echo_t *e)
{
    if (e->erle_out <= 0 || e->erle_in <= 0) return 0;
    return 10.0f * log10f(e->erle_in / e->erle_out);
}
