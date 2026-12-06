/*
 * dcmodem - ITU-T V.32bis data pump.
 *
 * Transmitter: 2400 baud on 1800 Hz, root-raised-cosine 25 % roll-off.
 *   8000 / 2400 = 3 1/3 samples per symbol, tabulated on a 24 kHz grid
 *   (symbol = 10 units, output sample = 3 units).
 * Receiver: near-end echo canceller, mix to baseband, RRC 50 % matched filter,
 *   square-law timing acquisition then Gardner tracking, 32-tap T/2 NLMS
 *   equalizer, decision-directed carrier PLL, 8-state Viterbi decoder for the
 *   V.32 rotationally invariant trellis code.
 * Tone detectors (40-sample DFT bins at 600/1800/3000 Hz, plus 1200/2400 for diagnostics) handle
 *   AA/AC/CA/CC and their phase reversals, and the arrival of S.
 *
 * Verified against spandsp (V.17 shares the trellis and constellations):
 *   constellations, trellis encoder, differential encoding, 4800 encoding,
 *   scrambler polynomials, R/E word sync patterns.
 * From memory of V.32/V.32bis (SPEC-CHECK): handshake timing, TRN dibit
 *   mapping, R3/E rate field contents, silences between segments.
 */
#include "v32bis.h"
#include "v32bis_tables.h"
#include <math.h>
#include <string.h>

#define BAUD         2400
#define SYM_UNITS    10
#define SAMPLE_UNITS 3
#define TX_TAB_LEN   (SYM_UNITS * V32_TX_SPAN)
#define TH           (8000.0f / (2.0f * BAUD))      /* 1.667 samples per half symbol */
#define AGC_TARGET   40.0f                          /* mean power of the ABCD / data constellations */
#ifndef V32_TKP
#define V32_TKP 0.0008f
#endif
#ifndef V32_TKI
#define V32_TKI 4e-6f
#endif
#define TACQ_SAMPLES 120                            /* 36 symbols for the initial timing estimate */

/* Rate word: (rates & 0x1660) | 0x8990; R sync (w & 0x888F) == 0x8880, E sync == 0x888F (spandsp) */
#define R_BASE       0x8990
#define R_SYNC_MASK  0x888F
#define R_SYNC       0x8880
#define E_SYNC       0x888F
#define RATE_MASK    0x1660

enum { RXM_OFF = 0, RXM_TRAIN4, RXM_DATA };

static float tx_pulse[TX_TAB_LEN];
static float rx_mf[V32_MF_TAPS];
static bool tables_ready;

/* V.32 8-state trellis encoder: next = enc[state][Y2Y1], Y0 = next >> 2 (as spandsp v17tx.c) */
static const uint8_t enc[8][4] = {
    { 0, 2, 3, 1 }, { 4, 7, 5, 6 }, { 1, 3, 2, 0 }, { 7, 4, 6, 5 },
    { 2, 0, 1, 3 }, { 6, 5, 7, 4 }, { 3, 1, 0, 2 }, { 5, 6, 4, 7 },
};
static uint8_t rev_s[8][4], rev_d[8][4];   /* predecessors of each state */

/* ABCD: A=(-6,-2) B=(2,-6) C=(6,2) D=(-2,6). By angle: C 18, D 108, A 198, B 288 degrees. */
enum { PA = 0, PB = 1, PC = 2, PD = 3 };
static const int by_angle[4] = { PC, PD, PA, PB };
static const int angle_of[4] = { 2, 3, 0, 1 };            /* inverse of by_angle */
/* 4800 bit/s differential code (equivalent to spandsp's encoder table):
 * q 0 -> +90, 1 -> +180, 2 -> 0, 3 -> +270 degrees */
static const int step4800[4] = { 1, 2, 0, 3 };
static const int q_of_step[4] = { 2, 0, 1, 3 };
/* TRN dibit (first bit MSB) -> state, as V.17 segment 2. SPEC-CHECK for V.32 TRN */
static const int trn_map[4] = { PC, PD, PB, PA };

static cf_t pt(v32_point_t p) { return cf_make((float)p.re, (float)p.im); }
static cf_t abcd(int i) { return pt(v32_const_abcd[i]); }

static const v32_point_t *table_for(int bits, int *n)
{
    switch (bits) {
    case 6: *n = 128; return v32_const_14400;
    case 5: *n = 64;  return v32_const_12000;
    case 4: *n = 32;  return v32_const_9600;
    case 3: *n = 16;  return v32_const_7200;
    default: *n = 4;  return v32_const_4800;
    }
}

static int bits_for_rate(int rate) { return rate / 2400; }   /* 14400 -> 6 ... 4800 -> 2 */

static int rate_from_bit(uint16_t b)
{
    switch (b) {
    case V32_RATE_14400: return 14400;
    case V32_RATE_12000: return 12000;
    case V32_RATE_9600:  return 9600;
    case V32_RATE_7200:  return 7200;
    case V32_RATE_4800:  return 4800;
    default: return 0;
    }
}

static uint16_t highest_rate_bit(uint16_t w)
{
    static const uint16_t order[5] = { V32_RATE_14400, V32_RATE_12000, V32_RATE_9600, V32_RATE_7200, V32_RATE_4800 };
    for (int i = 0; i < 5; i++) if (w & order[i]) return order[i];
    return 0;
}

/* Rates this receiver can sustain, judged from its training MSE (4-point
 * decisions, so the MSE is a clean noise estimate; constellation power 40).
 * The trellis gives about 4 dB, so these leave a few dB of margin. */
static uint16_t rates_for_mse(float mse)
{
    uint16_t r = V32_RATE_4800;
    if (mse < 0.8f)  r |= V32_RATE_7200;
    if (mse < 0.35f) r |= V32_RATE_9600;
    if (mse < 0.18f) r |= V32_RATE_12000;
    if (mse < 0.10f) r |= V32_RATE_14400;
    return r;
}

static void build_tables(void)
{
    if (tables_ready) return;
    dsp_init();
    for (int i = 0; i < TX_TAB_LEN; i++)
        tx_pulse[i] = dsp_rrc((float)(i - TX_TAB_LEN / 2) / SYM_UNITS, 0.25f);
    const float sps = 8000.0f / BAUD;
    float sum = 0;
    for (int i = 0; i < V32_MF_TAPS; i++) {
        rx_mf[i] = dsp_rrc((float)(i - V32_MF_TAPS / 2) / sps, 0.5f);
        sum += rx_mf[i];
    }
    for (int i = 0; i < V32_MF_TAPS; i++) rx_mf[i] *= 2.0f / sum;
    int cnt[8] = { 0 };
    for (int s = 0; s < 8; s++)
        for (int d = 0; d < 4; d++) {
            int ns = enc[s][d];
            rev_s[ns][cnt[ns]] = (uint8_t)s;
            rev_d[ns][cnt[ns]] = (uint8_t)d;
            cnt[ns]++;
        }
    tables_ready = true;
}

const char *v32_state_name(v32_state_t s)
{
    static const char *n[] = { "IDLE", "A_AC", "A_CA", "A_AC2", "A_GAP", "C_WAIT_AC", "C_AA", "C_CC",
                               "WAIT_TRAIN", "S", "SN", "TRN", "R", "SILENT_R", "E", "B1", "DATA", "FAILED" };
    return (unsigned)s < sizeof(n) / sizeof(n[0]) ? n[s] : "?";
}

/* ---------------- scramblers: answer tx uses 1+x^-5+x^-23, call tx 1+x^-18+x^-23 ---------------- */
static int tx_tap(const v32_t *m) { return m->cfg.role == V32_ANSWER ? 4 : 17; }
static int rx_tap(const v32_t *m) { return m->cfg.role == V32_ANSWER ? 17 : 4; }

static int scramble(v32_t *m, int in)
{
    v32_dsp_t *d = &m->d;
    int out = (in ^ (int)(d->tx_scr >> tx_tap(m)) ^ (int)(d->tx_scr >> 22)) & 1;
    d->tx_scr = (d->tx_scr << 1) | (uint32_t)out;
    return out;
}

static int descramble(v32_t *m, int in)
{
    v32_dsp_t *d = &m->d;
    int out = (in ^ (int)(d->rx_scr >> rx_tap(m)) ^ (int)(d->rx_scr >> 22)) & 1;
    d->rx_scr = (d->rx_scr << 1) | (uint32_t)(in & 1);
    return out;
}

static void state_tick(v32_t *m);
static void begin_data_rx(v32_t *m);

/* ================================ transmitter ================================ */

enum { TXS_SILENCE, TXS_AC, TXS_CA, TXS_AA, TXS_CC, TXS_S, TXS_SN, TXS_TRN, TXS_WORD, TXS_B1, TXS_DATA };

static int tx_kind(v32_state_t s)
{
    switch (s) {
    case V32_A_AC: case V32_A_AC2: return TXS_AC;
    case V32_A_CA: return TXS_CA;
    case V32_C_AA: return TXS_AA;
    case V32_C_CC: return TXS_CC;
    case V32_S: return TXS_S;
    case V32_SN: return TXS_SN;
    case V32_TRN: return TXS_TRN;
    case V32_R: case V32_E: return TXS_WORD;
    case V32_B1: return TXS_B1;
    case V32_DATA: return TXS_DATA;
    default: return TXS_SILENCE;
    }
}

static cf_t encode_bits(v32_t *m, int q, int nbits)
{
    v32_dsp_t *d = &m->d;
    if (nbits == 2) {
        d->tx_q4800 = (d->tx_q4800 + step4800[q & 3]) & 3;
        return abcd(by_angle[d->tx_q4800]);
    }
    int n;
    const v32_point_t *tab = table_for(nbits, &n);
    d->tx_diff = (d->tx_diff + (q & 3)) & 3;
    d->tx_conv = enc[d->tx_conv][d->tx_diff];
    int idx = ((q >> 2) << 3) | (d->tx_diff << 1) | ((d->tx_conv >> 2) & 1);
    return pt(tab[idx]);
}

static cf_t tx_symbol(v32_t *m)
{
    v32_dsp_t *d = &m->d;
    int sub = d->tx_sub++;
    switch (tx_kind(m->state)) {
    case TXS_AC: return abcd((sub & 1) ? PC : PA);
    case TXS_CA: return abcd((sub & 1) ? PA : PC);
    case TXS_AA: return abcd(PA);
    case TXS_CC: return abcd(PC);
    case TXS_S:  return abcd((sub & 1) ? PB : PA);
    case TXS_SN: return abcd((sub & 1) ? PD : PC);
    case TXS_TRN: {
        int b1 = scramble(m, 1), b2 = scramble(m, 1);
        int st = trn_map[(b1 << 1) | b2];
        d->tx_q4800 = angle_of[st];           /* R words continue differentially from here */
        return abcd(st);
    }
    case TXS_WORD: {
        int q = 0;
        for (int i = 0; i < 2; i++) {
            int bit = (d->tx_word >> d->tx_word_bit) & 1;
            d->tx_word_bit = (d->tx_word_bit + 1) & 15;
            q |= scramble(m, bit) << i;
        }
        return encode_bits(m, q, 2);
    }
    case TXS_B1:
    case TXS_DATA: {
        int nb = d->tx_bits_per_sym, q = 0;
        for (int i = 0; i < nb; i++) {
            int bit = 1;
            if (tx_kind(m->state) == TXS_DATA && m->cfg.get_bit) bit = m->cfg.get_bit(m->cfg.user);
            q |= scramble(m, bit) << i;
        }
        return encode_bits(m, q, nb);
    }
    default:
        return cf_make(0, 0);
    }
}

static float tx_sample(v32_t *m)
{
    v32_dsp_t *d = &m->d;
    d->tx_u += SAMPLE_UNITS;
    if (d->tx_u >= SYM_UNITS) {
        d->tx_u -= SYM_UNITS;
        state_tick(m);
        d->tx_head = (d->tx_head + 1) % V32_TX_SPAN;
        d->tx_sym[d->tx_head] = tx_symbol(m);
        d->tx_count++;
    }
    float re = 0, im = 0;
    int k = d->tx_head;
    for (int j = 0; j < V32_TX_SPAN; j++) {
        float h = tx_pulse[d->tx_u + SYM_UNITS * j];
        re += d->tx_sym[k].re * h;
        im += d->tx_sym[k].im * h;
        k = (k == 0) ? V32_TX_SPAN - 1 : k - 1;
    }
    float y = (re * dsp_cos(d->tx_ph) - im * dsp_sin(d->tx_ph)) * d->tx_gain;
    d->tx_ph += d->tx_inc;
    return y;
}

/* ================================ tone detectors ================================ */

static const float tone_hz[5] = { 600, 1200, 1800, 2400, 3000 };
enum { T600 = 0, T1200, T1800, T2400, T3000 };

static bool reversal(const cf_t *ph)
{
    /* ph[0] newest block, ph[2] two blocks ago */
    float dot = ph[0].re * ph[2].re + ph[0].im * ph[2].im;
    float mag = sqrtf(cf_pow(ph[0]) * cf_pow(ph[2]));
    return mag > 0 && dot < -0.25f * mag;
}

static void tone_sample(v32_t *m, float x)
{
    v32_dsp_t *d = &m->d;
    /* every bin has a whole number of cycles per 40-sample block, so the
     * phase reference simply restarts with each block */
    for (int k = 0; k < 5; k++) {
        uint32_t ph = (uint32_t)(int64_t)((float)d->tone_n * tone_hz[k] * (4294967296.0f / 8000.0f));
        d->tone_re[k] += x * dsp_cos(ph);
        d->tone_im[k] -= x * dsp_sin(ph);
    }
    d->tone_e += x * x;
    if (++d->tone_n < V32_TONE_N) return;

    float e = d->tone_e;
    for (int k = 0; k < 5; k++)
        d->p_tone[k] = (d->tone_re[k] * d->tone_re[k] + d->tone_im[k] * d->tone_im[k]) * 2.0f / V32_TONE_N;
    d->ph1800[2] = d->ph1800[1]; d->ph1800[1] = d->ph1800[0]; d->ph1800[0] = cf_make(d->tone_re[T1800], d->tone_im[T1800]);
    d->ph600[2] = d->ph600[1];   d->ph600[1] = d->ph600[0];   d->ph600[0] = cf_make(d->tone_re[T600], d->tone_im[T600]);
    d->e_block = e;
    const float thr = V32_TONE_N * 120.0f * 120.0f;     /* about -49 dBFS */
    bool loud = e > thr;
    /* During AA/AC/CA/CC our own tone leaks back through the hybrid before the
     * echo canceller has been trained. Judge the far end's tone against the
     * energy outside the bins we are transmitting in. */
    int k = tx_kind(m->state);
    float e_far = e;
    if (k == TXS_AC || k == TXS_CA) e_far -= d->p_tone[T600] + d->p_tone[T3000];
    if (k == TXS_AA || k == TXS_CC) e_far -= d->p_tone[T1800];
    if (e_far < 0) e_far = 0;
    bool loud_far = e_far > thr;
    bool aa = loud_far && d->p_tone[T1800] > 0.6f * e_far && (k == TXS_AC || k == TXS_CA || d->p_tone[T1800] > 0.6f * e);
    bool ac = loud_far && d->p_tone[T600] + d->p_tone[T3000] > 0.6f * e_far && (k == TXS_AA || k == TXS_CC || d->p_tone[T600] + d->p_tone[T3000] > 0.6f * e);
    /* S alternates A and B = A rotated 90 degrees: half its power is at the
     * carrier (1800 Hz) and half at carrier +/- 1200 Hz. AA is pure 1800, AC
     * is pure 600/3000, so S is the one with plenty of both. */
    bool s = loud && d->p_tone[T1800] > 0.25f * e && d->p_tone[T600] + d->p_tone[T3000] > 0.2f * e;
    /* A reversal inside a block cancels part of that block's tone, so the
     * check compares the newest block with the one two back, and asks only
     * that the tone was steady before (blocks k-2..k-4) and is back now. */
    d->aa_hist = (d->aa_hist << 1) | (aa ? 1u : 0u);
    d->ac_hist = (d->ac_hist << 1) | (ac ? 1u : 0u);
    d->rev_seen = false;
    if (m->state == V32_A_CA && (d->aa_hist & 0x1D) == 0x1D && reversal(d->ph1800)) d->rev_seen = true;
    if ((m->state == V32_C_AA || m->state == V32_C_CC) && (d->ac_hist & 0x1D) == 0x1D && reversal(d->ph600)) d->rev_seen = true;
    d->aa_blocks = aa ? d->aa_blocks + 1 : 0;
    d->ac_blocks = ac ? d->ac_blocks + 1 : 0;
    d->s_blocks = s ? d->s_blocks + 1 : 0;
    if (d->s_blocks == 3) d->s_event = true;          /* latched until the handshake consumes it */
    d->loud_blocks = loud ? d->loud_blocks + 1 : 0;

    d->tone_n = 0;
    d->tone_e = 0;
    memset(d->tone_re, 0, sizeof(d->tone_re));
    memset(d->tone_im, 0, sizeof(d->tone_im));
}

/* ================================ receiver ================================ */

static void rx_restart(v32_t *m)
{
    v32_dsp_t *d = &m->d;
    memset(d->eq, 0, sizeof(d->eq));
    memset(d->eq_in, 0, sizeof(d->eq_in));
    d->eq[V32_EQ_TAPS / 2] = cf_make(1, 0);
    d->theta = d->dtheta = 0;
    d->timing_int = 0;
    d->symbols = 0;
    d->mse = AGC_TARGET;
    d->carrier = true;
    d->carrier_off_count = 0;
    d->ref_pow = d->mf_pow;
    d->agc_gain = sqrtf(AGC_TARGET / (d->mf_pow + 1.0f));
    d->agc_fast = 480;
    d->tacq_n = 0;
    d->tacq = cf_make(0, 0);
    d->rx_mode = RXM_TRAIN4;
    d->rx_word = 0;
    d->rx_word_bits = 0;
    d->last_r = 0;
    d->r_repeats = 0;
    d->r_seen = d->e_seen = false;
}

static void rx_word_bit(v32_t *m, int bit)
{
    v32_dsp_t *d = &m->d;
    d->rx_word = (uint16_t)((d->rx_word >> 1) | (bit << 15));
    d->rx_word_bits++;
    uint16_t w = d->rx_word;
    uint16_t rb = (uint16_t)(w & RATE_MASK);
    if ((w & R_SYNC_MASK) == R_SYNC) {
        if (w == d->last_r && d->rx_word_bits == 16) d->r_repeats++;
        else { d->last_r = w; d->r_repeats = 1; }
        d->rx_word_bits = 0;
        if (d->r_repeats >= 2) d->r_seen = true;
    } else if ((w & R_SYNC_MASK) == E_SYNC && w != 0xFFFF && rb && rb == highest_rate_bit(rb) && d->r_seen &&
               d->rx_word_bits == 16) {
        /* E: sync plus exactly one rate bit, word-aligned with the R words before
         * it, and only after the R exchange (TRN and B1 descramble to all ones,
         * which also matches the sync; a rotated R word can match it too) */
        d->e_seen = true;
        d->e_word = w;
    }
}

static void viterbi_symbol(v32_t *m, cf_t z, cf_t *decision)
{
    v32_dsp_t *d = &m->d;
    int n;
    const v32_point_t *tab = table_for(d->rx_bits_per_sym, &n);
    float dist[8];
    int best[8];
    for (int k = 0; k < 8; k++) { dist[k] = 1e30f; best[k] = k; }
    for (int i = 0; i < n; i++) {
        float dr = z.re - tab[i].re, di = z.im - tab[i].im, e = dr * dr + di * di;
        if (e < dist[i & 7]) { dist[i & 7] = e; best[i & 7] = i; }
    }
    int nearest = 0;
    for (int k = 1; k < 8; k++) if (dist[k] < dist[nearest]) nearest = k;
    *decision = pt(tab[best[nearest]]);       /* tentative decision for equalizer and PLL */

    float npm[8];
    int slot = d->tb_pos;
    for (int ns = 0; ns < 8; ns++) {
        float bm = 1e30f;
        int bs = 0, bi = 0;
        for (int j = 0; j < 4; j++) {
            int s = rev_s[ns][j], dd = rev_d[ns][j];
            int sub = (dd << 1) | ((ns >> 2) & 1);
            float v = d->pm[s] + dist[sub];
            if (v < bm) { bm = v; bs = s; bi = best[sub]; }
        }
        npm[ns] = bm;
        d->tb_prev[slot][ns] = (uint8_t)bs;
        d->tb_idx[slot][ns] = (uint8_t)bi;
    }
    float mn = npm[0];
    int bstate = 0;
    for (int s = 1; s < 8; s++) if (npm[s] < mn) { mn = npm[s]; bstate = s; }
    for (int s = 0; s < 8; s++) d->pm[s] = npm[s] - mn;
    d->tb_pos = (d->tb_pos + 1) % V32_TB;
    if (d->tb_fill < V32_TB) { d->tb_fill++; return; }

    /* trace back to the oldest stored symbol */
    int s = bstate, t = slot, idx = 0;
    for (int k = 0; k < V32_TB; k++) {
        idx = d->tb_idx[t][s];
        s = d->tb_prev[t][s];
        t = (t == 0) ? V32_TB - 1 : t - 1;
    }
    int diff = (idx >> 1) & 3;
    int q = ((idx >> 3) << 2) | ((diff - d->rx_prev_diff) & 3);
    d->rx_prev_diff = diff;
    bool mute = d->rx_mute > 0;
    if (mute) d->rx_mute--;
    for (int i = 0; i < d->rx_bits_per_sym; i++) {
        int bit = descramble(m, (q >> i) & 1);
        if (!mute && m->cfg.put_bit) m->cfg.put_bit(m->cfg.user, bit);
    }
}

static void rx_symbol(v32_t *m)
{
    v32_dsp_t *d = &m->d;
    cf_t z = cf_make(0, 0);
    for (int i = 0; i < V32_EQ_TAPS; i++) z = cf_add(z, cf_mul(d->eq[i], d->eq_in[i]));
    cf_t rot = cf_make(cosf(d->theta), sinf(d->theta));
    cf_t zr = cf_mulconj(z, rot);

    cf_t dec;
    if (d->rx_mode == RXM_DATA && d->rx_bits_per_sym > 2) {
        viterbi_symbol(m, zr, &dec);
    } else {
        int b = 0;
        float be = 1e30f;
        for (int i = 0; i < 4; i++) {
            float e = cf_pow(cf_sub(zr, abcd(i)));
            if (e < be) { be = e; b = i; }
        }
        dec = abcd(b);
        /* 4800 differential decoding: used for R/E words and 4800 data */
        int a = angle_of[b];
        int q = q_of_step[(a - d->rx_last_phase) & 3];
        d->rx_last_phase = a;
        bool mute = d->rx_mode == RXM_DATA && d->rx_mute > 0;
        if (mute) d->rx_mute--;
        for (int i = 0; i < 2; i++) {
            int bit = descramble(m, (q >> i) & 1);
            if (d->rx_mode == RXM_DATA) { if (!mute && m->cfg.put_bit) m->cfg.put_bit(m->cfg.user, bit); }
            else rx_word_bit(m, bit);
        }
        /* E ends on a symbol boundary: the next symbol is B1 at the data rate */
        if (d->rx_mode == RXM_TRAIN4 && d->e_seen && m->rate) begin_data_rx(m);
    }

    cf_t err = cf_sub(dec, zr);
    d->mse += (cf_pow(err) - d->mse) * 0.02f;

    cf_t pc = cf_mulconj(zr, dec);
    float pe = atan2f(pc.im, pc.re);
    bool acq = d->symbols < 100;
    float kp = acq ? 0.1f : 0.03f, ki = acq ? 0.002f : 0.0003f;
    d->dtheta += ki * pe;
    if (d->dtheta > 0.1f) d->dtheta = 0.1f;
    if (d->dtheta < -0.1f) d->dtheta = -0.1f;
    d->theta += kp * pe + d->dtheta;
    if (d->theta > DCM_PI) d->theta -= 2 * DCM_PI;
    if (d->theta < -DCM_PI) d->theta += 2 * DCM_PI;

    float xin = 0;
    for (int i = 0; i < V32_EQ_TAPS; i++) xin += cf_pow(d->eq_in[i]);
    float mu = (d->symbols < 600 ? 0.3f : 0.1f) / (xin + 1.0f);
    if (d->symbols < V32_EQ_TAPS / 2) mu = 0;
    cf_t e2 = cf_scale(cf_mul(err, rot), mu);
    for (int i = 0; i < V32_EQ_TAPS; i++) d->eq[i] = cf_add(d->eq[i], cf_mulconj(e2, d->eq_in[i]));
    d->symbols++;
}

static void rx_half(v32_t *m, cf_t v)
{
    v32_dsp_t *d = &m->d;
    memmove(&d->eq_in[1], &d->eq_in[0], sizeof(cf_t) * (V32_EQ_TAPS - 1));
    d->eq_in[0] = v;
    d->half ^= 1;
    if (d->half) {
        if (d->rx_mode != RXM_OFF && d->tacq_n < 0) {
            cf_t dif = cf_sub(d->prev_sym, v);
            float e = dif.re * d->mid.re + dif.im * d->mid.im;
            const float lim = 4.0f * AGC_TARGET;
            if (e > lim) e = lim;
            if (e < -lim) e = -lim;
            bool acq = d->symbols < 100;
            float kp = acq ? 0.002f : V32_TKP, ki = acq ? 0.0f : V32_TKI;
            d->timing_int += ki * e;
            if (d->timing_int > 0.003f) d->timing_int = 0.003f;
            if (d->timing_int < -0.003f) d->timing_int = -0.003f;
            d->tnext += kp * e + d->timing_int;
            rx_symbol(m);
        }
        d->prev_sym = v;
    } else {
        d->mid = v;
    }
}

static void rx_sample(v32_t *m, float x)
{
    v32_dsp_t *d = &m->d;
    tone_sample(m, x);

    d->mf_hist[d->mf_pos] = cf_make(x * dsp_cos(d->rx_ph), -x * dsp_sin(d->rx_ph));
    d->rx_ph += d->rx_inc;
    if (++d->mf_pos >= V32_MF_TAPS) d->mf_pos = 0;
    cf_t y = cf_make(0, 0);
    int k = d->mf_pos;
    for (int i = 0; i < V32_MF_TAPS; i++) {
        y.re += rx_mf[i] * d->mf_hist[k].re;
        y.im += rx_mf[i] * d->mf_hist[k].im;
        if (++k >= V32_MF_TAPS) k = 0;
    }

    float p = cf_pow(y);
    d->mf_pow += (p - d->mf_pow) * (1.0f / 64.0f);
    if (d->carrier) {
        d->ref_pow += (d->mf_pow - d->ref_pow) * (d->agc_fast > 0 ? (1.0f / 64.0f) : (1.0f / 4096.0f));
        bool lost = d->mf_pow < 130.0f * 130.0f || d->mf_pow < 0.1f * d->ref_pow;
        d->carrier_off_count = lost ? d->carrier_off_count + 1 : 0;
        if (d->carrier_off_count > 128) d->carrier = false;
        float target = sqrtf(AGC_TARGET / (d->mf_pow + 1.0f));
        if (d->agc_fast > 0) { d->agc_fast--; d->agc_gain += (target - d->agc_gain) * (1.0f / 32.0f); }
        else d->agc_gain += (target - d->agc_gain) * (1.0f / 4096.0f);
    }
    y = cf_scale(y, d->agc_gain);

    if (d->rx_mode != RXM_OFF && d->tacq_n >= 0) {
        const float sps = 8000.0f / BAUD;
        uint32_t ph = (uint32_t)(int64_t)((float)d->tacq_n / sps * 4294967296.0f);
        float py = cf_pow(y);
        d->tacq.re += py * dsp_cos(ph);
        d->tacq.im -= py * dsp_sin(ph);
        if (++d->tacq_n >= TACQ_SAMPLES) {
            float tau0 = -atan2f(d->tacq.im, d->tacq.re) * sps / (2.0f * DCM_PI);
            float newest = (float)(TACQ_SAMPLES - 1);
            while (tau0 < newest) tau0 += sps;
            d->tnext = tau0 - newest;
            d->half = 0;
            d->tacq_n = -1;
        }
    }

    d->yq[0] = d->yq[1]; d->yq[1] = d->yq[2]; d->yq[2] = d->yq[3]; d->yq[3] = y;
    d->tnext -= 1.0f;
    while (d->tnext < -1.0f) {
        float mu = d->tnext + 2.0f;
        cf_t y0 = d->yq[0], y1 = d->yq[1], y2 = d->yq[2], y3 = d->yq[3], v;
        float c1r = -y0.re / 3 - y1.re / 2 + y2.re - y3.re / 6, c1i = -y0.im / 3 - y1.im / 2 + y2.im - y3.im / 6;
        float c2r = y0.re / 2 - y1.re + y2.re / 2, c2i = y0.im / 2 - y1.im + y2.im / 2;
        float c3r = -y0.re / 6 + y1.re / 2 - y2.re / 2 + y3.re / 6, c3i = -y0.im / 6 + y1.im / 2 - y2.im / 2 + y3.im / 6;
        v.re = ((c3r * mu + c2r) * mu + c1r) * mu + y1.re;
        v.im = ((c3i * mu + c2i) * mu + c1i) * mu + y1.im;
        d->tnext += TH;
        rx_half(m, v);
    }
}

/* ================================ handshake ================================ */

static int ms_sym(int ms) { return ms * BAUD / 1000; }

static void set_state(v32_t *m, v32_state_t s)
{
    m->state = s;
    m->t = 0;
    m->d.tx_count = 0;
    if (m->cfg.status) m->cfg.status(m->cfg.user, s, s == V32_DATA ? m->rate : 0);
}

static void start_word(v32_t *m, v32_state_t s, uint16_t w)
{
    m->d.tx_word = w;
    m->d.tx_word_bit = 0;
    set_state(m, s);
}

static void begin_data_tx(v32_t *m)
{
    v32_dsp_t *d = &m->d;
    d->tx_bits_per_sym = bits_for_rate(m->rate);
    d->tx_diff = 0;
    d->tx_conv = 0;
    set_state(m, V32_B1);
}

static void begin_data_rx(v32_t *m)
{
    v32_dsp_t *d = &m->d;
    d->rx_bits_per_sym = bits_for_rate(m->rate);
    d->rx_mode = RXM_DATA;
    d->tb_pos = d->tb_fill = 0;
    memset(d->pm, 0, sizeof(d->pm));
    d->rx_prev_diff = 0;
    /* The first symbols decode garbage (Viterbi filling, differential and
     * descrambler start-up). They fall in B1, which only carries ones. */
    d->rx_mute = 48;
}

/* Echo canceller schedule. It learns fast during our own first training,
 * when the far end is silent, and only tracks slowly once the far end talks
 * (its signal is uncorrelated with ours, so slow NLMS stays unbiased). */
static void ec_schedule(v32_t *m)
{
    v32_dsp_t *d = &m->d;
    if (m->cfg.echo_bulk == -2) return;
    bool measure = m->cfg.echo_bulk < 0;
    bool own_first = !m->second_training && (m->state == V32_S || m->state == V32_SN || m->state == V32_TRN);
    if (own_first) {
        /* S is periodic, so its cross-correlation has peaks every symbol:
         * measure the echo delay on TRN, which is random. */
        if (m->state == V32_S && m->t == 0) {
            ec_set_mu(&d->ec, measure ? 0.0f : 0.5f);
        } else if (m->state == V32_TRN && m->t == 1 && measure) {
            ec_delay_start(&d->ec);
        } else if (m->state == V32_TRN && m->t == 400 && measure) {
            m->ec_delay_measured = ec_delay_finish(&d->ec);
            ec_set_mu(&d->ec, 0.5f);
        } else if (m->state == V32_TRN && m->t == 1300) {
            ec_set_mu(&d->ec, 0.2f);
        } else if (m->state == V32_TRN && m->t == 1800) {
            ec_set_mu(&d->ec, 0.05f);
        }
    } else if (m->state == V32_DATA) {
        /* Very slow tracking only: NLMS misadjustment with the far signal
         * present is roughly mu/2 relative to it (0.0005 -> about -36 dB). */
        if (d->ec.mu > 0 || d->ec_trained) ec_set_mu(&d->ec, 0.0005f);
    } else if (m->state >= V32_WAIT_TRAIN) {
        /* Trained already; the far end may start at any moment, and a fast
         * update while it talks would knock the taps off. Hold them. */
        if (d->ec.mu > 0 && !(m->state == V32_TRN && !m->second_training)) ec_set_mu(&d->ec, 0.0f), d->ec_trained = true;
    }
}

static void state_tick(v32_t *m)
{
    v32_dsp_t *d = &m->d;
    m->elapsed++;
    if (m->state != V32_IDLE && m->state != V32_DATA && m->state != V32_FAILED &&
        m->elapsed > ms_sym(m->cfg.handshake_timeout_ms)) {
        set_state(m, V32_FAILED);
        return;
    }
    ec_schedule(m);
    m->t++;

    switch (m->state) {
    /* ---------------- answer ---------------- */
    case V32_A_AC:
        /* SPEC-CHECK: AC for at least 64T; reverse to CA once AA is detected */
        if (m->t >= 64 && d->aa_blocks >= 8) set_state(m, V32_A_CA);
        else if (m->t > ms_sym(m->cfg.ac_timeout_ms)) set_state(m, V32_FAILED);
        break;
    case V32_A_CA:
        /* wait for the caller's AA->CC reversal; tolerate a caller that never reverses */
        if (d->rev_seen || m->t > ms_sym(2000)) set_state(m, V32_A_AC2);
        break;
    case V32_A_AC2:
        if (m->t >= 64) set_state(m, V32_A_GAP);  /* SPEC-CHECK */
        break;
    case V32_A_GAP:
        if (m->t >= 16) set_state(m, V32_S);       /* SPEC-CHECK */
        break;

    /* ---------------- call (used by the simulator) ---------------- */
    case V32_C_WAIT_AC:
        if (d->ac_blocks >= 4) set_state(m, V32_C_AA);
        break;
    case V32_C_AA:
        /* SPEC-CHECK: caller reverses AA->CC 64T after it detects the AC->CA reversal */
        if (m->cc_countdown == 0 && m->t > 32 && d->rev_seen) m->cc_countdown = 64;
        if (m->cc_countdown > 0 && --m->cc_countdown == 0) set_state(m, V32_C_CC);
        break;
    case V32_C_CC:
        if ((m->t > 64 && d->rev_seen) || d->s_blocks >= 2) set_state(m, V32_WAIT_TRAIN);
        break;

    /* ---------------- shared ---------------- */
    case V32_WAIT_TRAIN:
        /* The answerer's S arrives: (re)start the receiver. We are silent here,
         * so steady energy is the answerer too (in case S was missed while we
         * were still finishing CC); the receiver can acquire on SN/TRN. */
        if (d->rx_mode == RXM_OFF && (d->s_event || d->loud_blocks >= 8)) { d->s_event = false; rx_restart(m); }
        if (d->rx_mode == RXM_TRAIN4 && d->r_seen) {
            /* got R1: offer what we both support in R2 */
            m->train_mse = d->mse;
            uint16_t r2 = (uint16_t)((d->last_r & (uint16_t)m->cfg.rates & rates_for_mse(d->mse) & RATE_MASK) | R_BASE);
            d->tx_word = r2;
            set_state(m, V32_S);
        }
        break;
    case V32_S:
        if (m->t >= 256) set_state(m, V32_SN);
        break;
    case V32_SN:
        if (m->t >= 16) set_state(m, V32_TRN);
        break;
    case V32_TRN:
        /* First TRN 2048T (V.32 allows longer than the 1280T minimum; SPEC-CHECK
         * the upper limit) so the echo canceller converges further. */
        if (m->t >= (m->second_training ? 512 : 2048)) {
            uint16_t w;
            if (m->cfg.role == V32_ANSWER && !m->second_training) w = (uint16_t)((m->cfg.rates & RATE_MASK) | R_BASE);  /* R1 */
            else if (m->cfg.role == V32_ANSWER) w = (uint16_t)(R_SYNC | m->rate_bit);                             /* R3: SPEC-CHECK */
            else w = d->tx_word;                                                                                   /* R2 */
            start_word(m, V32_R, w);
            d->s_event = false;                  /* anything so far was our own S */
            if (m->cfg.role == V32_CALL) { d->r_seen = false; d->r_repeats = 0; }
        }
        break;
    case V32_R:
        if (m->cfg.role == V32_ANSWER && !m->second_training) {
            /* R1 until the caller's S shows up */
            if (d->s_event) { d->s_event = false; rx_restart(m); set_state(m, V32_SILENT_R); }
        } else if (m->cfg.role == V32_ANSWER) {
            /* R3 until the caller's E */
            if (d->e_seen) m->e_pending = true;
        } else {
            /* caller: R2 until R3 (the answerer retrains first, so restart on its S).
             * R3 carries a single rate bit and none of the 0x0110 base bits; that is
             * how it is told apart from R1 here. SPEC-CHECK the R3 format. */
            if (d->s_event) { d->s_event = false; rx_restart(m); }
            if (d->r_seen && d->rx_mode == RXM_TRAIN4 && (d->last_r & 0x0110) == 0) {
                m->rate_bit = highest_rate_bit(d->last_r & RATE_MASK);
                m->rate = rate_from_bit(m->rate_bit);
                if (!m->rate) { set_state(m, V32_FAILED); break; }
                m->e_pending = true;
            }
        }
        /* E follows a complete R word, so the receiver finds it word-aligned */
        if (m->e_pending && d->tx_word_bit == 0) {
            m->e_pending = false;
            start_word(m, V32_E, (uint16_t)(E_SYNC | m->rate_bit));
        }
        break;
    case V32_SILENT_R:
        if (d->r_seen) {
            /* In data mode our residual echo adds to the line noise. We were silent
             * during the caller's training, so our input power is its power now;
             * the residual was measured in the first 64T of R1. */
            float far_pow = m->in_pow > 1.0f ? m->in_pow : 1.0f;
            m->train_mse = d->mse + AGC_TARGET * m->echo_res_pow / far_pow;
            uint16_t common = (uint16_t)(d->last_r & (uint16_t)m->cfg.rates & rates_for_mse(m->train_mse) & RATE_MASK);
            m->rate_bit = highest_rate_bit(common);
            m->rate = rate_from_bit(m->rate_bit);
            if (!m->rate) { set_state(m, V32_FAILED); break; }
            m->second_training = true;
            set_state(m, V32_S);
        }
        break;
    case V32_E:
        if (d->tx_count >= 8) begin_data_tx(m);   /* one 16-bit word at 2 bits/symbol */
        break;
    case V32_B1:
        if (m->t >= 128) set_state(m, V32_DATA);  /* SPEC-CHECK: B1 = 128T scrambled ones */
        break;
    default:
        break;
    }
}

/* ================================ public ================================ */

void v32_init(v32_t *m, const v32_config_t *cfg)
{
    build_tables();
    memset(m, 0, sizeof(*m));
    m->cfg = *cfg;
    if (!(m->cfg.rates & V32_RATE_ALL)) m->cfg.rates = V32_RATE_ALL;
    if (m->cfg.handshake_timeout_ms <= 0) m->cfg.handshake_timeout_ms = 20000;
    if (m->cfg.ac_timeout_ms <= 0) m->cfg.ac_timeout_ms = 3000;
    m->state = V32_IDLE;
}

void v32_start(v32_t *m)
{
    v32_config_t cfg = m->cfg;
    int16_t *tap = m->clean_tap;
    memset(m, 0, sizeof(*m));
    m->cfg = cfg;
    m->clean_tap = tap;
    v32_dsp_t *d = &m->d;
    d->tx_inc = d->rx_inc = dsp_hz_to_phase_inc(1800.0f);
    float rms = dsp_db_to_amp(cfg.tx_dbfs) / sqrtf(2.0f);
    d->tx_gain = rms / sqrtf(AGC_TARGET / 2.0f);
    d->agc_gain = 0.01f;
    d->tacq_n = -1;
    ec_init(&d->ec, cfg.echo_bulk < 0 ? 0 : cfg.echo_bulk);
    m->ec_delay_measured = -1;
    set_state(m, cfg.role == V32_ANSWER ? V32_A_AC : V32_C_WAIT_AC);
}

void v32_stop(v32_t *m) { set_state(m, V32_IDLE); }

void v32_process(v32_t *m, const int16_t *rx, int16_t *tx, int n)
{
    for (int i = 0; i < n; i++) {
        if (m->state == V32_IDLE) { tx[i] = 0; continue; }
        float t = tx_sample(m);
        tx[i] = dsp_sat16(t);
        float clean = m->cfg.echo_bulk == -2 ? (float)rx[i] : ec_process(&m->d.ec, (float)tx[i], (float)rx[i]);
        if (m->clean_tap) m->clean_tap[i] = dsp_sat16(clean);
        m->in_pow += (clean * clean - m->in_pow) * (1.0f / 1024.0f);
        /* Answerer: the first 64T of R1 come before the caller can possibly
         * react, with the canceller frozen: what is left is residual echo + noise. */
        if (m->cfg.role == V32_ANSWER && m->state == V32_R && !m->second_training && m->t < 64) {
            m->res_acc += clean * clean;
            m->res_n++;
            m->echo_res_pow = m->res_acc / (float)m->res_n;
        }
        rx_sample(m, clean);
    }
}
