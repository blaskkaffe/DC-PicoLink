/*
 * dcmodem - V.21 300 bit/s FSK, used by V.8 for CM / JM / CJ.
 *
 * Channel 1 (caller transmits): mark 980 Hz, space 1180 Hz.
 * Channel 2 (answer transmits): mark 1650 Hz, space 1850 Hz.
 */
#ifndef DCM_FSK_H
#define DCM_FSK_H

#include "dsp.h"

typedef enum { FSK_V21_CH1 = 1, FSK_V21_CH2 = 2 } fsk_channel_t;

typedef int  (*fsk_get_bit_fn)(void *user);     /* -1 = nothing to send (stop transmitting) */
typedef void (*fsk_put_bit_fn)(void *user, int bit);

typedef struct {
    uint32_t ph, inc_mark, inc_space;
    float amp;
    int bit;
    float t;                 /* samples into the current bit (fractional) */
    bool on;
    fsk_get_bit_fn get_bit;
    void *user;
} fsk_tx_t;

#define FSK_WIN 27           /* correlator window: one bit (26.67 samples) */

typedef struct {
    uint32_t ph_m, ph_s, inc_mark, inc_space;
    cf_t hm[FSK_WIN], hs[FSK_WIN];
    cf_t sm, ss;             /* running sums over the window */
    float pow_hist[FSK_WIN], pow_sum;
    int pos;
    float baud_phase;        /* 0..1 position within the current bit */
    int last_soft;
    biquad_t bp1, bp2;       /* channel filter: rejects the other V.21 channel (our own echo) */
    bool carrier;
    int carrier_count;
    fsk_put_bit_fn put_bit;
    void *user;
} fsk_rx_t;

void fsk_tx_init(fsk_tx_t *t, fsk_channel_t ch, float dbfs, fsk_get_bit_fn fn, void *user);
float fsk_tx_sample(fsk_tx_t *t);          /* returns 0 when off */
void fsk_rx_init(fsk_rx_t *r, fsk_channel_t ch, fsk_put_bit_fn fn, void *user);
void fsk_rx_sample(fsk_rx_t *r, float x);

#endif
