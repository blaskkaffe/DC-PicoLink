/*
 * dcmodem - ITU-T V.34 modem (full duplex), first stage: 2400 symbols/s in both directions,
 * 2400 .. 21600 bit/s.
 *
 * The answer modem picks both symbol rates (INFO1a), so a V.34 caller connects at 2400 baud
 * here even when it could do more; INFO0a offers no optional symbol rate. Higher symbol rates
 * (3000/3200/3429 baud, up to 33600 bit/s) are the next stage: the data encoder already handles
 * them (lib/v34_data.c), the receiver needs fractional samples per symbol.
 *
 * Start-up after V.8 (clause 11, full duplex):
 *   Phase 2: INFO0 exchange (600 bit/s DPSK), tones A/B with phase reversals (round-trip
 *            delay), line probing L1/L2 in both directions, INFO1c / INFO1a
 *   Phase 3: answer S S' PP TRN J (its echo canceller trains), then call S S' PP TRN J
 *   Phase 4: S S' / J' TRN, MP exchange (rates, trellis, precoding), E, B1, data
 *
 * What we ask of the far transmitter (our receiver's choice): 16-state code, minimum
 * constellation, no non-linear encoding, no precoding (MP type 0), no auxiliary channel, the
 * high carrier, no pre-emphasis. What the far end asks of our transmitter is done: carrier,
 * 16/32/64-state code, constellation shaping, precoding coefficients (MP type 1). Not done yet:
 * pre-emphasis filters 1-10 and power reduction requested in INFO1c, the non-linear encoder,
 * retrains and rate renegotiation, and the half-duplex mode.
 *
 * Details from the V.34 text as read through its PDF (figures not readable there) are marked
 * SPEC-CHECK in v34.c and listed in docs/spec-verify.md.
 */
#ifndef DCM_V34_H
#define DCM_V34_H

#include "v34_data.h"
#include "v34_info.h"
#include "echo.h"

typedef enum { V34_ANSWER = 0, V34_CALL = 1 } v34_role_t;

typedef enum {
    V34_IDLE = 0,
    V34_P2,          /* phase 2: INFO0, tones, probing, INFO1 */
    V34_P3,          /* phase 3: training */
    V34_P4,          /* phase 4: TRN, MP, E */
    V34_DATA,
    V34_FAILED
} v34_state_t;

typedef void (*v34_status_fn)(void *user, v34_state_t state, int rate);

/* default symbol rates: 2400, 2743, 2800 baud. From 3000 baud the caller's echo-cancelled receive loses
 * SNR in simulation and the rate ends below what 2800 baud gives; baud_mask 63 enables all six (33600) */
#define V34_BAUD_DEFAULT 0x07

typedef struct {
    v34_role_t role;
    int min_rate, max_rate;          /* data rates we accept (bit/s) */
    float tx_dbfs;                   /* nominal transmit power */
    int echo_bulk;                   /* audio-path delay for the echo canceller, -1 = measure */
    int baud_mask;                   /* symbol rates we may use, bit s = index s (2400 is always allowed); 0 = V34_BAUD_DEFAULT */
    int p1_silence_ms;               /* silence before INFO0 (75 = end of phase 1; 0 when V.8 already waited) */
    v34_get_bit_fn get_bit;
    v34_put_bit_fn put_bit;
    v34_status_fn status;
    void (*log)(void *user, const char *msg);   /* optional: step-by-step trace */
    void *user;
} v34_config_t;

#define V34_TX_SPAN  16
#define V34_MF_TAPS  97
#define V34_EQ_TAPS  32

typedef struct {
    v34_config_t cfg;
    v34_state_t state;
    int step;                        /* sub-step of the current phase (see v34.c) */
    long t;                          /* samples in the current step */
    long elapsed;                    /* samples since start */
    int rate;                        /* data rate agreed */
    int rtd_ms;                      /* round-trip delay measured in phase 2 */
    char why[48];                    /* reason for V34_FAILED */

    /* ---- phase 2 ---- */
    dpsk_tx_t itx;
    dpsk_rx_t irx;
    v34_info_rx_t inf;
    uint8_t ibits[V34_INFO_MAX_BITS + 32];
    int inbits, ipos;
    bool info0_ok, info1_ok;
    v34_info0_t far_info0;
    v34_info1c_t info1c;             /* received (answer) or sent (call) */
    v34_info1a_t info1a;
    uint32_t tone_ph, tone_inc, guard_ph, guard_inc;
    float tone_gain, guard_gain, tone_sign;
    int lp_n;                        /* L1/L2: samples sent */
    float lp_gain;
    /* tone / reversal detector at the far end's tone (B at the answerer, A at the caller) */
    float det_re, det_im, det_e, noise_re, noise_im;
    int det_n;
    cf_t det_prev;
    int tone_blocks, tone_miss, rev_count;
    long rev_at[3];
    long my_rev_at;
    bool tone_on, reversal;
    /* L1/L2 analysis */
    float lp_acc[26][2], lp_pow[26], lp_var[26];
    int lp_windows;
    cf_t lp_x1[26], lp_x2[26];       /* last two L2 window values per tone */
    float lp_snr_db;
    int cap[6];                      /* bit/s our receiver can take at each symbol rate (probe) */
    bool cap_hi[6];                  /* and with which carrier */
    float lp_det_re, lp_det_im, lp_noise, lpa_buf[160];
    int lp_det_n, lp_det_hits, lpa_n;

    /* ---- phases 3, 4, data ---- */
    int s_tx, s_rx;                  /* symbol rate index each way (0 = 2400) */
    bool hi_tx, hi_rx;               /* high carrier each way */
    bool far16;                      /* the far end asked for the 16-point TRN/MP constellation */
    /* transmitter */
    uint32_t tx_ph, tx_inc;
    float tx_gain;                   /* grid units -> int16 */
    cf_t tx_sym[V34_TX_SPAN];
    int tx_head, tx_u;
    bool tx_qam;                     /* symbols (phase 3+) rather than phase 2 signals */
    int tx_kind, tx_count;           /* what is being sent, symbols of it so far */
    v34_scr_t tx_scr;
    int tx_z;
    uint8_t tx_bits[200];            /* J / MP / E bits being sent */
    int tx_nbits, tx_bitpos, tx_repeat;
    bool mp_acked_tx;                /* we have received the far end's MP: our MP' has ack set */
    int mp_sent;
    float data_scale;                /* sqrt(2 / average data constellation power) */
    v34_enc_t enc;
    cf_t tx_frame[8];
    int tx_fpos;
    /* receiver */
    echo_t ec;
    bool ec_trained, rx_trained;
    uint32_t rx_ph, rx_inc;
    cf_t mf_hist[V34_MF_TAPS];
    int mf_pos;
    float mf_pow, agc_gain, ref_pow, floor_pow;
    int agc_fast;
    bool carrier;
    int carrier_off;
    cf_t yq[16];                     /* interpolator history (IP_TAPS in v34.c) */
    float rx_sps;                    /* samples per symbol of the received signal */
    int mf_taps;
    float amp;                       /* nominal transmit amplitude (int16 units, rms) */
    float tnext, timing_int;
    int half, tacq_n;
    cf_t tacq, prev_sym, mid;
    cf_t eq[V34_EQ_TAPS], eq_in[V34_EQ_TAPS];
    float theta, dtheta;
    long symbols;
    float mse;
    int rx_mode;                     /* see v34.c */
    int rx_count;
    cf_t s_hist[3];
    v34_scr_t rx_scr;
    int rx_z;
    uint32_t rx_shift;               /* last 32 descrambled bits */
    long rx_bitn, j_at;
    uint16_t j_last;
    uint8_t mp_bits[200];
    int mp_n;
    bool far_mp, far_mp_ack, far_e, j_seen, jd_seen, s_seen, sbar_seen;
    int my_ca, my_ac;                /* the maxima in the MP we send */
    int far_max_ca, far_max_ac, far_trellis, far_mask, far_type;
    bool far_shaping;
    float far_h[3][2];
    int ones_run;
    float train_mse;
    float p4_mse;                    /* far phase 4 TRN, received while we send TRN too */
    int p4_n, p4_cnt;
    cf_t pp_buf[12];                 /* first PP symbols, for the alignment search */
    int sbar_run, pp_off;
    int floor_warm;                  /* samples since the S detector was armed in phase 3 */                    /* symbols in a row turned 180 degrees (S -> S-bar) */
    v34_dec_t dec;
    int16_t *clean_tap;
} v34_t;

void v34_init(v34_t *m, const v34_config_t *cfg);
/* Begin phase 2 (call after V.8; starts with the 75 ms silence that ends phase 1). */
void v34_start(v34_t *m);
void v34_stop(v34_t *m);
void v34_process(v34_t *m, const int16_t *rx, int16_t *tx, int n);
static inline bool v34_has_carrier(const v34_t *m) { return m->carrier; }
static inline void v34_set_clean_tap(v34_t *m, int16_t *buf) { m->clean_tap = buf; }
const char *v34_state_name(v34_state_t s);

#endif
