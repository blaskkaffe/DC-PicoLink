/*
 * dcmodem - ITU-T V.32bis data pump (4800..14400 bit/s, 2400 baud, 1800 Hz).
 *
 * Both directions share the band, so each side cancels its own echo. The
 * start-up follows V.32/V.32bis:
 *
 *   answer: AC ... CA ... AC | S SN TRN R1 | (silent) | S SN TRN R3 ... E B1 data
 *   call:   AA ......... CC  | (silent)    | S SN TRN R2 .........   E B1 data
 *
 * Each modem trains its echo canceller during its own TRN while the other is
 * silent. Items taken from memory of the ITU text rather than verified are
 * marked SPEC-CHECK in v32bis.c and listed in docs/spec-verify.md.
 */
#ifndef DCM_V32BIS_H
#define DCM_V32BIS_H

#include "dsp.h"
#include "echo.h"

/* Rate bits, as carried in the R1/R2/R3/E words */
#define V32_RATE_4800   0x0020
#define V32_RATE_7200   0x0040
#define V32_RATE_9600   0x0200
#define V32_RATE_12000  0x0400
#define V32_RATE_14400  0x1000
#define V32_RATE_ALL    (V32_RATE_4800 | V32_RATE_7200 | V32_RATE_9600 | V32_RATE_12000 | V32_RATE_14400)

typedef enum { V32_ANSWER = 0, V32_CALL = 1 } v32_role_t;

typedef enum {
    V32_IDLE = 0,
    /* answer */
    V32_A_AC,          /* AC, waiting for the caller's AA */
    V32_A_CA,          /* CA (first reversal), waiting for the caller's AA->CC reversal */
    V32_A_AC2,         /* AC again (second reversal) */
    V32_A_GAP,         /* short silence before training */
    /* call */
    V32_C_WAIT_AC,     /* silent, waiting for AC */
    V32_C_AA,          /* AA, waiting for the AC->CA reversal */
    V32_C_CC,          /* CC, waiting for the CA->AC reversal */
    /* shared */
    V32_WAIT_TRAIN,    /* silent, receiving the other side's S/SN/TRN/R */
    V32_S,
    V32_SN,
    V32_TRN,
    V32_R,             /* sending R1 (answer), R2 (call) or R3 (answer, second time) */
    V32_SILENT_R,      /* answer: silent after R1, waiting for R2 */
    V32_E,
    V32_B1,
    V32_DATA,
    V32_FAILED
} v32_state_t;

typedef int  (*v32_get_bit_fn)(void *user);
typedef void (*v32_put_bit_fn)(void *user, int bit);
typedef void (*v32_status_fn)(void *user, v32_state_t state, int rate);

typedef struct {
    v32_role_t role;
    int rates;               /* V32_RATE_* mask offered */
    float tx_dbfs;
    int echo_bulk;           /* fixed audio-path delay in samples, or -1 = measure it, -2 = no echo canceller
                                (replaying a recording that is already echo-cancelled) */
    int handshake_timeout_ms;
    int ac_timeout_ms;       /* answer: give up if no AA within this time (automode fallback) */
    v32_get_bit_fn get_bit;
    v32_put_bit_fn put_bit;
    v32_status_fn status;
    void *user;
} v32_config_t;

#define V32_TX_SPAN   12     /* symbols in the transmit pulse */
#define V32_MF_TAPS   53     /* receive matched filter at 8 kHz (+/-8 symbols) */
#define V32_EQ_TAPS   32     /* T/2 equalizer: 16 symbols */
#define V32_TB        16     /* Viterbi traceback depth, symbols */
#define V32_TONE_N    40     /* tone detector block, samples */

typedef struct {
    /* transmitter */
    uint32_t tx_ph, tx_inc;
    float tx_gain;
    cf_t tx_sym[V32_TX_SPAN];
    int tx_head, tx_u;
    uint32_t tx_scr;
    int tx_bits_per_sym;     /* data mode: 2 (4800) .. 6 (14400) */
    int tx_diff, tx_conv, tx_q4800;
    int tx_sub;              /* position within S/SN/AC alternation */
    uint16_t tx_word;        /* R or E word being repeated */
    int tx_word_bit;
    int tx_count;            /* symbols sent in the current state */

    /* receiver front end */
    uint32_t rx_ph, rx_inc;
    cf_t mf_hist[V32_MF_TAPS];
    int mf_pos;
    float mf_pow, agc_gain, ref_pow, noise_pow;
    int agc_fast;
    bool agc_frozen;
    bool carrier;
    int carrier_on_count, carrier_off_count;
    cf_t yq[4];
    float tnext, timing_int;
    int half;
    int tacq_n;
    cf_t tacq;
    cf_t prev_sym, mid;
    cf_t eq[V32_EQ_TAPS], eq_in[V32_EQ_TAPS];
    float theta, dtheta;
    long symbols;
    float mse;
    int rx_mode;             /* what the decoder expects (see v32bis.c) */
    int rx_bits_per_sym;
    int rx_last_phase;       /* 4800 differential decoding */
    uint32_t rx_scr;
    uint16_t rx_word;
    int rx_word_bits;
    uint16_t last_r;         /* last R word seen */
    int r_repeats;
    bool r_seen, e_seen;
    uint16_t e_word;
    /* Viterbi */
    float pm[8];
    uint8_t tb_prev[V32_TB][8];
    uint8_t tb_idx[V32_TB][8];
    int tb_pos, tb_fill;
    int rx_prev_diff;
    int rx_mute;             /* data symbols still to discard after entering data mode */

    /* tone detectors: 600, 1200, 1800, 2400, 3000 Hz */
    float tone_re[5], tone_im[5], tone_e;
    int tone_n;
    long tone_ref;           /* absolute sample index of the current block */
    cf_t ph1800[3], ph600[3];/* phasors of the last three blocks */
    float p_tone[5], e_block;
    int aa_blocks, ac_blocks, s_blocks, loud_blocks;
    bool s_event;
    bool rev_seen;
    uint32_t aa_hist, ac_hist;      /* presence of each tone in recent blocks, bit 0 = newest */

    echo_t ec;
    bool ec_trained;
} v32_dsp_t;

typedef struct {
    v32_config_t cfg;
    v32_state_t state;
    int t;                   /* symbols in state */
    long elapsed;            /* symbols since start */
    int rate;                /* agreed data rate, bit/s */
    uint16_t rate_bit;
    bool second_training;    /* answer: S/SN/TRN before R3 */
    int ec_delay_measured;
    int cc_countdown;
    bool e_pending;
    float res_acc;
    int res_n;
    float echo_res_pow;      /* residual echo + noise power after our own training */
    float train_mse;         /* receiver MSE at the end of training (used to pick the rate) */
    int16_t *clean_tap;
    float in_pow;            /* smoothed power of the (echo-cancelled) input */
    v32_dsp_t d;
} v32_t;

void v32_init(v32_t *m, const v32_config_t *cfg);
void v32_start(v32_t *m);
void v32_stop(v32_t *m);
void v32_process(v32_t *m, const int16_t *rx, int16_t *tx, int n);
/* Optional: v32_process also writes its echo-cancelled input here (n samples), for capture/replay. */
static inline void v32_set_clean_tap(v32_t *m, int16_t *buf) { m->clean_tap = buf; }
const char *v32_state_name(v32_state_t s);
static inline bool v32_carrier(const v32_t *m) { return m->d.carrier; }

#endif
