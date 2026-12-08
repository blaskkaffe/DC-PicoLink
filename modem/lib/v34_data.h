/*
 * dcmodem - V.34 data mode: the mapping-frame encoder and decoder (V.34 clauses 7 to 9).
 *
 *   bits -> scrambler -> data frame / mapping frame parsing (b, r, SWP) -> shell mapper (K bits
 *   -> 8 ring indices) -> 2D points from the superconstellation (Q bits, ring) -> differential
 *   encoding and 90-degree rotations -> precoder -> 4D trellis encoder (16, 32 or 64 states)
 *   with superframe sync inversions -> eight 2D points per mapping frame
 *
 * The decoder undoes it for a transmitter that does not precode (we ask the far end for zero
 * precoding coefficients and no non-linear encoding, MP type 0) with the 16-state code (our MP
 * asks for it): 4D Viterbi on the received points, then inverse mapping, shell unmapping and
 * descrambling. Our own transmitter does whatever the far end's MP asks: precoder, non-linear
 * encoder, 16/32/64-state code, minimum or expanded constellation.
 *
 * Points are in the units of the V.34 grid (odd integers; the superconstellation's point 0 is
 * (1, 1)). The modem scales them to its transmit level.
 *
 * Standard data: the superconstellation is generated from its definition (clause 9.5) and the
 * frame parameters from the formulas of clause 8; sim/test_v34_data.c checks both against the
 * tables in spandsp (an independent copy of the standard's figures). From spandsp's reading of
 * the figures (not checkable here, marked SPEC-CHECK): Table 13 and the trellis encoders.
 */
#ifndef DCM_V34_DATA_H
#define DCM_V34_DATA_H

#include "dsp.h"

#define V34_NRATES 6                  /* symbol rate index: 2400, 2743, 2800, 3000, 3200, 3429 */

typedef struct {
    int s_idx;                        /* symbol rate index */
    int rate;                         /* primary bit rate (no auxiliary channel) */
    int J, P;                         /* data frames per superframe, mapping frames per data frame */
    int N;                            /* bits per data frame */
    int b;                            /* bits in a high mapping frame (low frames: b - 1) */
    int r;                            /* high mapping frames per data frame */
    int K, q, M, L;                   /* shell bits, Q bits per 2D symbol, rings, points */
    bool expanded;
} v34_params_t;

/* Fills p for this symbol rate and bit rate; false if the combination does not exist. */
bool v34_params(v34_params_t *p, int s_idx, int rate, bool expanded);
int v34_symbol_rate_min(int s_idx);   /* lowest and highest bit rate at a symbol rate */
int v34_symbol_rate_max(int s_idx);
float v34_baud(int s_idx);            /* exact symbol rate */
float v34_carrier(int s_idx, bool high);

/* The quarter superconstellation, labels 0..415 (clause 9.5). */
extern int8_t v34_qsc[416][2];
void v34_tables_init(void);

/* scramblers: GPC 1+x^-18+x^-23 (call modem transmits), GPA 1+x^-5+x^-23 (answer modem) */
typedef struct { uint32_t reg; int tap; } v34_scr_t;
void v34_scr_init(v34_scr_t *s, bool call_modem_tx);
int v34_scramble(v34_scr_t *s, int bit);
int v34_descramble(v34_scr_t *s, int bit);

typedef int  (*v34_get_bit_fn)(void *user);       /* data bit to send (1 when idle) */
typedef void (*v34_put_bit_fn)(void *user, int bit);

/* ---------------- encoder ---------------- */
typedef struct {
    v34_params_t p;
    int trellis;                      /* 0 = 16 states, 1 = 32, 2 = 64 */
    bool nonlinear;                   /* theta = 0.3125 (the far end's MP asked for it) */
    float h[3][2];                    /* precoder coefficients (re, im), 0 = none */
    v34_scr_t scr;
    v34_get_bit_fn get_bit;
    void *user;
    /* state */
    int z, y0, conv;
    int mf;                           /* mapping frame within the data frame */
    int df;                           /* data frame within the superframe */
    int swp_acc;
    int v0_idx;
    float x[3][2];                    /* precoder delay line x(n-1..n-3) */
    float c[2], pv[2];                /* c(n), p(n) for the next 2D symbol */
    uint32_t frames;
} v34_enc_t;

void v34_enc_init(v34_enc_t *e, const v34_params_t *p, bool call_modem, v34_get_bit_fn fn, void *user);
/* Clear the scrambler, trellis, differential encoder and precoder (before B1). */
void v34_enc_reset(v34_enc_t *e);
/* B1: the next data frame is sent as the last one of a superframe. */
void v34_enc_start_b1(v34_enc_t *e);
/* Next mapping frame: eight 2D points (x(n), grid units). */
void v34_enc_frame(v34_enc_t *e, cf_t out[8]);

/* ---------------- decoder (16-state code, no precoding at the far end) ---------------- */
#define V34_TB 20                     /* Viterbi decision delay, 4D symbols */

typedef struct {
    v34_params_t p;
    v34_scr_t scr;
    v34_put_bit_fn put_bit;
    void *user;
    /* Viterbi */
    float pm[16];
    struct { uint8_t prev, s0, s1; int8_t pt[2][2]; } tb[V34_TB][16];
    int tb_pos, tb_fill;
    cf_t r2d;                         /* first 2D point of the current 4D symbol */
    int half;
    long sym4;                        /* 4D symbols received since the frame start */
    /* inverse mapping, behind the Viterbi */
    int z;
    int mf, df, swp_acc, v0_idx;      /* framing of the decided symbols */
    int dec_n;                        /* 4D symbols collected for the current mapping frame */
    int8_t dpt[8][2];
    uint8_t du0[4];
    /* framing of the arriving symbols (for V0 in the Viterbi) */
    int rx_mf, rx_df, rx_v0_idx, rx_4d;
    uint8_t v0_pending[V34_TB + 4];
    uint32_t frames, bad_frames;
    int mute;                         /* bits still to discard (B1) */
    float mse;                        /* mean squared distance to the decided point */
} v34_dec_t;

void v34_dec_init(v34_dec_t *d, const v34_params_t *p, bool far_is_call_modem, v34_put_bit_fn fn, void *user);
void v34_dec_reset(v34_dec_t *d);
void v34_dec_start_b1(v34_dec_t *d);
/* One received 2D point (grid units). Returns the decided point, delayed by the Viterbi, for
 * the equalizer and carrier loops it is the nearest-point decision instead (see *slicer). */
void v34_dec_point(v34_dec_t *d, cf_t r, cf_t *slicer);

#endif
