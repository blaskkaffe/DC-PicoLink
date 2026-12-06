/*
 * dcmodem - ITU-T V.22bis / V.22 data pump (2400 / 1200 bit/s, 600 baud QAM)
 *
 * Answer role is what the Dreamcast-facing device uses. The call role exists
 * so the simulator can play the Dreamcast's side, and for future use.
 *
 * Answer modem: transmits on the 2400 Hz carrier, receives on 1200 Hz.
 * Call modem:   transmits on the 1200 Hz carrier, receives on 2400 Hz.
 */
#ifndef DCM_V22BIS_H
#define DCM_V22BIS_H

#include "dsp.h"
#include "tones.h"

typedef enum { V22_ANSWER = 0, V22_CALL = 1 } v22_role_t;

typedef enum {
    V22_IDLE = 0,
    V22_ANS_TONE,       /* answer: 2100 Hz answer tone */
    V22_ANS_GAP,        /* answer: 75 ms silence after answer tone */
    V22_USB1,           /* answer: unscrambled binary 1 at 1200, waiting for caller */
    V22_WAIT_ANS,       /* call: silent, waiting for answer tone */
    V22_WAIT_USB1,      /* call: silent, waiting for USB1 */
    V22_CALL_DELAY,     /* call: 456 ms silence */
    V22_S1,             /* sending S1 (V.22bis rate-indication pattern) */
    V22_SB1_1200,       /* scrambled binary 1 at 1200 */
    V22_SB1_2400,       /* scrambled binary 1 at 2400 */
    V22_DATA,           /* data transfer */
    V22_FAILED
} v22_state_t;

typedef int  (*v22_get_bit_fn)(void *user);          /* next data bit to send (1 = idle mark) */
typedef void (*v22_put_bit_fn)(void *user, int bit); /* received data bit */
typedef void (*v22_status_fn)(void *user, v22_state_t state, int rate);

typedef struct {
    v22_role_t role;
    int max_rate;            /* 1200 or 2400 */
    float tx_dbfs;           /* transmit level, dBFS (sine-referenced) */
    int ans_tone_ms;         /* answer tone duration (V.22bis: 2600..4000 ms) */
    bool ans_phase_reversals;
    int handshake_timeout_ms;
    v22_get_bit_fn get_bit;
    v22_put_bit_fn put_bit;
    v22_status_fn status;
    void *user;
} v22_config_t;

#define V22_TX_SPAN 8                /* pulse span, symbols */
#define V22_RX_MF_TAPS 107           /* matched filter taps at 8 kHz (+/-4 symbols) */
#define V22_EQ_TAPS 16               /* T/2-spaced equalizer taps */

typedef struct {
    float carrier_hz;
    uint32_t ph, inc;
    float gain;
    int rate;
    cf_t sym[V22_TX_SPAN];           /* ring of recent symbols */
    int sym_head;
    int u;                           /* time since last symbol, in 1/3-sample units (symbol = 40) */
    uint32_t scr;
    int scr_ones;
    int quad;
    int s1_toggle;
    int mode;                        /* what the symbol generator emits */
    anstone_t ans;
} v22_tx_t;

typedef struct {
    float carrier_hz;
    uint32_t ph, inc;
    cf_t mf_hist[V22_RX_MF_TAPS];
    int mf_pos;
    float mf_pow, agc_gain, ref_pow, noise_pow;
    int agc_fast;
    int jump_count;
    bool carrier;
    int carrier_on_count, carrier_off_count;
    /* timing recovery */
    cf_t y[4];                       /* last four MF outputs */
    float tnext;
    int tacq_n;                      /* >= 0 while estimating initial timing */
    cf_t tacq;                     /* next half-symbol time relative to newest sample */
    float timing_int;
    int half;                        /* 0 = mid-symbol sample, 1 = symbol sample */
    cf_t prev_sym, mid;
    /* equalizer + carrier recovery */
    cf_t eq[V22_EQ_TAPS];
    cf_t eq_in[V22_EQ_TAPS];
    float eq_mu, eq_centroid;
    float theta, dtheta;
    bool slicer16;
    int prev_quad;
    float mse;
    /* bit streams */
    int last_dibit;
    int usb1_count, s1_count, s1_miss, same_count;
    uint32_t dscr_a, dscr_b;         /* descramblers for the 1200 and 2400 hypotheses */
    int dscr_a_ones, dscr_b_ones;
    int ones_a, ones_b;              /* consecutive descrambled ones */
    int rate;                        /* decided receive rate, 0 = undecided */
    long symbols;
    tonedet_t ansdet;                /* call role: answer tone detector */
} v22_rx_t;

typedef struct {
    v22_config_t cfg;
    v22_state_t state;
    int timer;                       /* tx symbols (or samples in tone states) left in state */
    int elapsed;                     /* samples since start */
    bool far_v22bis;                 /* far end sent S1 */
    bool s1_seen_and_ended;
    bool sb1_seen;                   /* far end's scrambled ones detected (latched) */
    int after_s1_symbols;
    int rate;                        /* connected rate */
    v22_tx_t tx;
    v22_rx_t rx;
} v22_t;

void v22_init(v22_t *m, const v22_config_t *cfg);
void v22_start(v22_t *m);                     /* begin answer sequence or call sequence */
/* Answer role only: the answer tone (or V.32 AC) was already sent by someone else (automode).
 * Starts with gap_ms of silence (V.22bis: 75 ms after ANS), then USB1. */
void v22_start_after_ans(v22_t *m, int gap_ms);
void v22_stop(v22_t *m);
/* Process one block: rx = samples from line, tx = samples to line. */
void v22_process(v22_t *m, const int16_t *rx, int16_t *tx, int n);
const char *v22_state_name(v22_state_t s);
static inline bool v22_carrier(const v22_t *m) { return m->rx.carrier; }

#endif
