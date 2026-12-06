/*
 * dcmodem - near-end echo canceller for full-duplex same-band modems
 * (V.32bis now, V.34 later).
 *
 * Our own transmitted samples leak back into the receive path through the
 * analog hybrid. This adaptive FIR (NLMS) models that leakage and subtracts
 * it. A bulk delay in front of the FIR covers the fixed latency of the audio
 * path (DMA lead + codec filters), which can be 100+ samples on hardware, so
 * the taps are spent only on the hybrid's actual impulse response.
 *
 * The bulk delay can be measured automatically: run ec_delay_* while we
 * transmit and the far end is silent (our training sequence).
 */
#ifndef DCM_ECHO_H
#define DCM_ECHO_H

#include <stdint.h>
#include <stdbool.h>

#ifndef EC_TAPS
#define EC_TAPS      64          /* 8 ms of hybrid response */
#endif
#define EC_MAX_BULK  512         /* up to 64 ms of fixed audio-path delay */
#define EC_HIST      (EC_MAX_BULK + EC_TAPS)
#define EC_XC_LAGS   EC_MAX_BULK /* lags searched by the delay estimator */

typedef struct {
    float h[EC_TAPS];
    float x[EC_HIST * 2];        /* tx history, duplicated so a window is always contiguous */
    int pos;
    int bulk;
    float xpow;                  /* energy of the current tap window */
    int xpow_refresh;
    float mu;                    /* NLMS step, 0 = frozen */
    /* delay estimator */
    bool est_on;
    int est_n;
    float xc[EC_XC_LAGS];
    float erle_in, erle_out;     /* smoothed powers before/after cancellation */
} echo_t;

void ec_init(echo_t *e, int bulk_delay);
/* Feed one sample: tx is what we are sending now, rx what we receive now.
 * Returns rx with the echo estimate removed. */
float ec_process(echo_t *e, float tx, float rx);
static inline void ec_set_mu(echo_t *e, float mu) { e->mu = mu; }
/* Bulk delay estimation by cross-correlation (far end must be silent). */
void ec_delay_start(echo_t *e);
/* Call after enough samples (>= 2000). Sets the bulk delay; returns it, or -1 if no clear peak. */
int ec_delay_finish(echo_t *e);
/* Echo return loss enhancement achieved so far, dB. */
float ec_erle_db(const echo_t *e);

#endif
