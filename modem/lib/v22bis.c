/*
 * dcmodem - ITU-T V.22bis / V.22 data pump
 *
 * Transmitter: 600 baud, root-raised-cosine (75 % roll-off) pulse shaping.
 *   8000 Hz / 600 Bd = 13 1/3 samples per symbol, so the pulse is tabulated on
 *   a 24 kHz grid: one symbol = 40 grid units, one output sample = 3 units.
 *   Every output sample then lands exactly on a table entry (no interpolation).
 *
 * Receiver: mix to baseband, RRC matched filter at 8 kHz, AGC, cubic
 *   interpolator driven by a Gardner timing loop (T/2 samples), 16-tap T/2
 *   fractionally spaced LMS equalizer, decision-directed carrier PLL,
 *   differential decoding and two parallel descramblers (1200 and 2400 bit/s
 *   hypotheses) used for automatic rate detection during the handshake.
 *
 * Items whose exact values must be checked against the ITU-T text are marked
 * "SPEC-CHECK" and listed in docs/spec-verify.md.
 */
#include "v22bis.h"
#include <math.h>
#include <string.h>

#define SYM_UNITS   40                    /* 1/3-sample units per symbol */
#define SAMPLE_UNITS 3
#define TX_TAB_LEN  (SYM_UNITS * V22_TX_SPAN)
#define BAUD        600
#define TH          (DCM_FS / (2.0f * BAUD))   /* samples per half symbol = 6.667 */
#define ROLLOFF     0.75f                 /* SPEC-CHECK: V.22 75 % roll-off */
#define AGC_TARGET  10.0f
#define TACQ_SAMPLES 160                  /* 12 symbols */
#ifndef CENTROID_K
#define CENTROID_K  (-0.002f)                /* samples per symbol per tap of centroid error */
#endif                 /* mean symbol power of the constellation */

static float tx_pulse[TX_TAB_LEN];
static float rx_mf[V22_RX_MF_TAPS];
static bool tables_ready;

/* SPEC-CHECK: V.22bis 16-point signal space, index = quadrant*4 + (Q3,Q4).
 * Rotating any quadrant's four points by 90 degrees gives the next quadrant's
 * points in the same order, so (Q3,Q4) is rotation invariant. */
static const cf_t constellation[16] = {
    {  1,  1 }, {  3,  1 }, {  1,  3 }, {  3,  3 },
    { -1,  1 }, { -1,  3 }, { -3,  1 }, { -3,  3 },
    { -1, -1 }, { -3, -1 }, { -1, -3 }, { -3, -3 },
    {  1, -1 }, {  1, -3 }, {  3, -1 }, {  3, -3 },
};
/* SPEC-CHECK: V.22 Table 1: dibit 00 -> +90, 01 -> 0, 10 -> +180, 11 -> +270 degrees */
static const int phase_steps[4] = { 1, 0, 2, 3 };
static const int step_to_dibit[4] = { 1, 0, 2, 3 };
/* SPEC-CHECK: 1200 bit/s uses the (Q3,Q4) = 01 point of each quadrant */
#define INNER_1200 1

enum { TXM_SILENCE, TXM_ANS, TXM_USB1, TXM_S1, TXM_SB1, TXM_DATA };

static void build_tables(void)
{
    if (tables_ready) return;
    dsp_init();
    for (int i = 0; i < TX_TAB_LEN; i++)
        tx_pulse[i] = dsp_rrc((float)(i - TX_TAB_LEN / 2) / SYM_UNITS, ROLLOFF);
    float sum = 0;
    const float sps = (float)DCM_FS / BAUD;
    for (int i = 0; i < V22_RX_MF_TAPS; i++) {
        rx_mf[i] = dsp_rrc((float)(i - V22_RX_MF_TAPS / 2) / sps, ROLLOFF);
        sum += rx_mf[i];
    }
    /* DC gain 2 compensates the 1/2 lost when mixing a real signal to baseband */
    for (int i = 0; i < V22_RX_MF_TAPS; i++) rx_mf[i] *= 2.0f / sum;
    tables_ready = true;
}

const char *v22_state_name(v22_state_t s)
{
    static const char *n[] = { "IDLE", "ANS_TONE", "ANS_GAP", "USB1", "WAIT_ANS", "WAIT_USB1",
                               "CALL_DELAY", "S1", "SB1_1200", "SB1_2400", "DATA", "FAILED" };
    return (unsigned)s < sizeof(n) / sizeof(n[0]) ? n[s] : "?";
}

/* ---------------- scrambler (SPEC-CHECK: 1 + x^-14 + x^-17, 64-ones inverter) ---------------- */
static int scramble(uint32_t *reg, int *ones, int in)
{
    if (*ones >= 64) { in ^= 1; *ones = 0; }
    int out = (in ^ (int)(*reg >> 13) ^ (int)(*reg >> 16)) & 1;
    *reg = (*reg << 1) | (uint32_t)out;
    if (out) (*ones)++; else *ones = 0;
    return out;
}

static int descramble(uint32_t *reg, int *ones, int in)
{
    int out = (in ^ (int)(*reg >> 13) ^ (int)(*reg >> 16)) & 1;
    *reg = (*reg << 1) | (uint32_t)in;
    if (*ones >= 64) { out ^= 1; *ones = 0; }
    if (in) (*ones)++; else *ones = 0;
    return out;
}

/* ================================ transmitter ================================ */

static void tx_init(v22_tx_t *t, const v22_config_t *cfg)
{
    memset(t, 0, sizeof(*t));
    t->carrier_hz = cfg->role == V22_ANSWER ? 2400.0f : 1200.0f;
    t->inc = dsp_hz_to_phase_inc(t->carrier_hz);
    /* complex baseband power = mean symbol power (10); passband power = 5 */
    float rms = dsp_db_to_amp(cfg->tx_dbfs) / sqrtf(2.0f);
    t->gain = rms / sqrtf(AGC_TARGET / 2.0f);
    t->rate = 1200;
    t->mode = TXM_SILENCE;
    anstone_init(&t->ans, cfg->tx_dbfs, cfg->ans_phase_reversals);
}

static cf_t tx_symbol(v22_t *m)
{
    v22_tx_t *t = &m->tx;
    int b1, b2, inner = INNER_1200;

    switch (t->mode) {
    case TXM_USB1:
        b1 = b2 = 1;
        break;
    case TXM_S1:
        b1 = b2 = t->s1_toggle;
        t->s1_toggle ^= 1;
        break;
    case TXM_SB1:
    case TXM_DATA: {
        int d1 = 1, d2 = 1;
        if (t->mode == TXM_DATA && m->cfg.get_bit) {
            d1 = m->cfg.get_bit(m->cfg.user);
            d2 = m->cfg.get_bit(m->cfg.user);
        }
        b1 = scramble(&t->scr, &t->scr_ones, d1);
        b2 = scramble(&t->scr, &t->scr_ones, d2);
        if (t->rate == 2400) {
            int d3 = 1, d4 = 1;
            if (t->mode == TXM_DATA && m->cfg.get_bit) {
                d3 = m->cfg.get_bit(m->cfg.user);
                d4 = m->cfg.get_bit(m->cfg.user);
            }
            int b3 = scramble(&t->scr, &t->scr_ones, d3);
            int b4 = scramble(&t->scr, &t->scr_ones, d4);
            inner = (b3 << 1) | b4;
        }
        break;
    }
    default:
        return cf_make(0, 0);
    }
    t->quad = (t->quad + phase_steps[(b1 << 1) | b2]) & 3;
    return constellation[(t->quad << 2) | inner];
}

static void state_tick(v22_t *m);

static float tx_sample(v22_t *m)
{
    v22_tx_t *t = &m->tx;
    t->u += SAMPLE_UNITS;
    if (t->u >= SYM_UNITS) {
        t->u -= SYM_UNITS;
        state_tick(m);                    /* handshake runs on our own symbol clock */
        t->sym_head = (t->sym_head + 1) % V22_TX_SPAN;
        t->sym[t->sym_head] = tx_symbol(m);
    }
    if (t->mode == TXM_ANS)
        return anstone_next(&t->ans);

    float re = 0, im = 0;
    int k = t->sym_head;
    for (int j = 0; j < V22_TX_SPAN; j++) {
        float h = tx_pulse[t->u + SYM_UNITS * j];
        re += t->sym[k].re * h;
        im += t->sym[k].im * h;
        k = (k == 0) ? V22_TX_SPAN - 1 : k - 1;
    }
    float y = (re * dsp_cos(t->ph) - im * dsp_sin(t->ph)) * t->gain;
    t->ph += t->inc;
    return y;
}

/* ================================ receiver ================================ */

static void rx_reset_tracking(v22_rx_t *r)
{
    memset(r->eq, 0, sizeof(r->eq));
    memset(r->eq_in, 0, sizeof(r->eq_in));
    r->eq[V22_EQ_TAPS / 2] = cf_make(1, 0);
    r->theta = r->dtheta = 0;
    r->timing_int = 0;
    r->symbols = 0;
    r->mse = 10;
    r->eq_centroid = 0;
}

static void rx_init(v22_rx_t *r, const v22_config_t *cfg)
{
    memset(r, 0, sizeof(*r));
    r->carrier_hz = cfg->role == V22_ANSWER ? 1200.0f : 2400.0f;
    r->inc = dsp_hz_to_phase_inc(r->carrier_hz);
    r->agc_gain = 0.01f;
    r->tacq_n = -1;
    r->prev_quad = 0;
    rx_reset_tracking(r);
    tonedet_init(&r->ansdet, 2100.0f, 160);
}

static int point_index(float x, float y)
{
    int q;
    if (x > 0 && y >= 0) q = 0;
    else if (x <= 0 && y > 0) q = 1;
    else if (x < 0 && y <= 0) q = 2;
    else q = 3;
    for (int i = 0; i < q; i++) { float t = x; x = y; y = -t; }   /* rotate back to quadrant 0 */
    int inner = (x > 2.0f ? 1 : 0) | (y > 2.0f ? 2 : 0);
    return (q << 2) | inner;
}

static float slice_axis(float v)
{
    return v > 2.0f ? 3.0f : v > 0.0f ? 1.0f : v > -2.0f ? -1.0f : -3.0f;
}

static void rx_bits(v22_t *m, int idx)
{
    v22_rx_t *r = &m->rx;
    int quad = idx >> 2, inner = idx & 3;
    int dibit = step_to_dibit[(quad - r->prev_quad) & 3];
    r->prev_quad = quad;
    int b1 = dibit >> 1, b2 = dibit & 1, b3 = inner >> 1, b4 = inner & 1;

    /* raw (unscrambled) pattern detectors for USB1 and S1 */
    r->usb1_count = (dibit == 3) ? r->usb1_count + 1 : 0;
    r->same_count = (dibit == r->last_dibit) ? r->same_count + 1 : 0;   /* any steady tone-like pattern */
    /* S1 = alternating 00/11 dibits. Allow one stray symbol (acquisition
     * noise) before restarting the count. */
    if ((dibit == 0 && r->last_dibit == 3) || (dibit == 3 && r->last_dibit == 0)) {
        r->s1_count++;
        r->s1_miss = 0;
    } else if (r->s1_count > 0 && ++r->s1_miss <= 1) {
        /* tolerate */
    } else {
        r->s1_count = 0;
        r->s1_miss = 0;
    }
    r->last_dibit = dibit;

    /* 1200 bit/s hypothesis */
    int a1 = descramble(&r->dscr_a, &r->dscr_a_ones, b1);
    int a2 = descramble(&r->dscr_a, &r->dscr_a_ones, b2);
    /* All-ones input also descrambles to all ones, so USB1 would look like
     * SB1. Random data almost never has 8 consecutive 11 dibits. */
    r->ones_a = (a1 && a2 && r->usb1_count < 8) ? r->ones_a + 2 : 0;
    /* 2400 bit/s hypothesis */
    int c1 = descramble(&r->dscr_b, &r->dscr_b_ones, b1);
    int c2 = descramble(&r->dscr_b, &r->dscr_b_ones, b2);
    int c3 = descramble(&r->dscr_b, &r->dscr_b_ones, b3);
    int c4 = descramble(&r->dscr_b, &r->dscr_b_ones, b4);
    r->ones_b = (c1 && c2 && c3 && c4 && r->usb1_count < 8) ? r->ones_b + 4 : 0;

    /* Deliver as soon as the far end may be sending data: it can enter data
     * mode a few ms before our own transmitter finishes its training. */
    bool deliver = m->state == V22_DATA || (m->state == V22_SB1_2400 && r->rate == 2400) ||
                   (m->state == V22_SB1_1200 && m->sb1_seen && !m->far_v22bis);
    if (deliver && m->cfg.put_bit) {
        if (r->rate == 2400) {
            m->cfg.put_bit(m->cfg.user, c1);
            m->cfg.put_bit(m->cfg.user, c2);
            m->cfg.put_bit(m->cfg.user, c3);
            m->cfg.put_bit(m->cfg.user, c4);
        } else {
            m->cfg.put_bit(m->cfg.user, a1);
            m->cfg.put_bit(m->cfg.user, a2);
        }
    }
}

static void rx_symbol(v22_t *m)
{
    v22_rx_t *r = &m->rx;
    cf_t z = cf_make(0, 0);
    for (int i = 0; i < V22_EQ_TAPS; i++) z = cf_add(z, cf_mul(r->eq[i], r->eq_in[i]));

    cf_t rot = cf_make(cosf(r->theta), sinf(r->theta));
    cf_t zr = cf_mulconj(z, rot);                 /* de-rotate by carrier phase */

    cf_t d;
    if (r->slicer16) {
        d = cf_make(slice_axis(zr.re), slice_axis(zr.im));
    } else {
        int best = 0;
        float bd = 1e30f;
        for (int q = 0; q < 4; q++) {
            float e = cf_pow(cf_sub(zr, constellation[(q << 2) | INNER_1200]));
            if (e < bd) { bd = e; best = q; }
        }
        d = constellation[(best << 2) | INNER_1200];
    }

    cf_t err = cf_sub(d, zr);
    r->mse += (cf_pow(err) - r->mse) * 0.02f;

    /* carrier PLL (second order) */
    cf_t pc = cf_mulconj(zr, d);
    float pe = atan2f(pc.im, pc.re);
    bool acquiring = r->symbols < 60;
    float kp = acquiring ? 0.15f : 0.06f, ki = acquiring ? 0.004f : 0.0008f;
    r->dtheta += ki * pe;
    if (r->dtheta > 0.2f) r->dtheta = 0.2f;
    if (r->dtheta < -0.2f) r->dtheta = -0.2f;
    r->theta += kp * pe + r->dtheta;
    if (r->theta > DCM_PI) r->theta -= 2 * DCM_PI;
    if (r->theta < -DCM_PI) r->theta += 2 * DCM_PI;

    /* LMS equalizer update, error rotated back to the equalizer's frame */
    /* normalised LMS: step scaled by the equalizer input energy, so a wrong
     * AGC estimate early in the call cannot make the update unstable */
    float xin = 0;
    for (int i = 0; i < V22_EQ_TAPS; i++) xin += cf_pow(r->eq_in[i]);
    float mu = (r->symbols < 300 ? 0.6f : 0.25f) / (xin + 1.0f);
    if (r->symbols < 16) mu = 0;            /* let the delay line fill first */
    /* USB1 and S1 are periodic (energy at 2-4 discrete frequencies only).
     * Adapting on them trains the equalizer to a solution that is only right
     * at those frequencies, so hold it until scrambled data arrives. */
    if (r->same_count >= 3 || r->s1_count >= 3) mu = 0;
    cf_t e2 = cf_scale(cf_mul(err, rot), mu);
    const float leak = 1.0f - 2e-5f;        /* tiny leakage keeps unused taps from wandering */
    float cen_num = 0, cen_den = 1e-9f;
    for (int i = 0; i < V22_EQ_TAPS; i++) {
        r->eq[i] = cf_scale(cf_add(r->eq[i], cf_mulconj(e2, r->eq_in[i])), leak);
        float w = cf_pow(r->eq[i]);
        cen_num += w * (float)i;
        cen_den += w;
    }
    /* Anchor timing to the equalizer's centre of mass. Without this, the
     * timing loop and a fractionally spaced equalizer can trade delay between
     * them and the taps slowly walk out of the window under clock offset. */
    r->eq_centroid = cen_num / cen_den - (float)(V22_EQ_TAPS / 2);

    r->symbols++;
    rx_bits(m, point_index(d.re, d.im));
}

static void rx_half_sample(v22_t *m, cf_t v)
{
    v22_rx_t *r = &m->rx;
    memmove(&r->eq_in[1], &r->eq_in[0], sizeof(cf_t) * (V22_EQ_TAPS - 1));
    r->eq_in[0] = v;
    r->half ^= 1;
    if (r->half) {
        if (r->carrier && r->tacq_n < 0) {
            /* Gardner timing error: late sampling gives e < 0 */
            cf_t dif = cf_sub(r->prev_sym, v);
            float e = dif.re * r->mid.re + dif.im * r->mid.im;
            if (e > 20.0f) e = 20.0f;
            if (e < -20.0f) e = -20.0f;
            /* Proportional-only pull-in first: an integrator running during
             * the initial phase pull winds up and leaves a long-lasting
             * timing error that 16-point decisions cannot tolerate. */
            bool acquiring = r->symbols < 60;
            float kp = acquiring ? 0.010f : 0.004f, ki = acquiring ? 0.0f : 2e-5f;
            r->timing_int += ki * e;
            /* 0.01 sample per symbol = 750 ppm, far beyond V.22bis tolerances */
            if (r->timing_int > 0.01f) r->timing_int = 0.01f;
            if (r->timing_int < -0.01f) r->timing_int = -0.01f;
            r->tnext += kp * e + r->timing_int + CENTROID_K * r->eq_centroid;
            rx_symbol(m);
        }
        r->prev_sym = v;
    } else {
        r->mid = v;
    }
}

static void rx_sample(v22_t *m, float x)
{
    v22_rx_t *r = &m->rx;

    if (m->cfg.role == V22_CALL)
        tonedet_sample(&r->ansdet, x, 0.6f, 300.0f);

    /* mix down and matched-filter */
    r->mf_hist[r->mf_pos] = cf_make(x * dsp_cos(r->ph), -x * dsp_sin(r->ph));
    r->ph += r->inc;
    if (++r->mf_pos >= V22_RX_MF_TAPS) r->mf_pos = 0;
    cf_t y = cf_make(0, 0);
    int k = r->mf_pos;
    for (int i = 0; i < V22_RX_MF_TAPS; i++) {
        y.re += rx_mf[i] * r->mf_hist[k].re;
        y.im += rx_mf[i] * r->mf_hist[k].im;
        if (++k >= V22_RX_MF_TAPS) k = 0;
    }

    /* Carrier detect and AGC.
     * On:  above an absolute floor (~ -43 dBFS) and 9 dB above the tracked
     *      noise floor, for 8 ms.
     * Off: 10 dB below the level seen while locked (or below ~ -48 dBFS) for
     *      16 ms. Relative loss detection catches short gaps (e.g. the 75 ms
     *      silence after the answer tone) even when line noise is high. */
    float p = cf_pow(y);
    r->mf_pow += (p - r->mf_pow) * (1.0f / 64.0f);
    const float on_thr = 232.0f * 232.0f, off_thr = 130.0f * 130.0f;
    if (!r->carrier) {
        /* noise floor: fast down, very slow up, so a new signal is not absorbed */
        float k = r->mf_pow < r->noise_pow ? (1.0f / 64.0f) : (1.0f / 16384.0f);
        r->noise_pow += (r->mf_pow - r->noise_pow) * k;
        bool above = r->mf_pow > on_thr && r->mf_pow > 8.0f * r->noise_pow;
        r->carrier_on_count = above ? r->carrier_on_count + 1 : 0;
        if (r->carrier_on_count > 64) {
            r->carrier = true;
            r->carrier_off_count = 0;
            r->ref_pow = r->mf_pow;
            r->agc_gain = sqrtf(AGC_TARGET / r->mf_pow);
            r->agc_fast = 480;              /* 60 ms of fast AGC while the signal settles */
            rx_reset_tracking(r);
            r->tacq_n = 0;                  /* start the square-law timing estimate */
            r->tacq = cf_make(0, 0);
        }
    } else {
        r->ref_pow += (r->mf_pow - r->ref_pow) * (r->agc_fast > 0 ? (1.0f / 64.0f) : (1.0f / 4096.0f));
        /* A jump of 6 dB or more means a new, stronger signal (e.g. a weak
         * out-of-band leak such as V.32 AC, followed by the real V.22bis
         * signal): re-acquire from scratch rather than keep a receiver that
         * was trained on the wrong thing. */
        r->jump_count = (r->agc_fast == 0 && r->mf_pow > 4.0f * r->ref_pow) ? r->jump_count + 1 : 0;
        if (r->jump_count > 64) {
            r->jump_count = 0;
            r->ref_pow = r->mf_pow;
            r->agc_gain = sqrtf(AGC_TARGET / r->mf_pow);
            r->agc_fast = 480;
            rx_reset_tracking(r);
            r->tacq_n = 0;
            r->tacq = cf_make(0, 0);
        }
        bool lost = r->mf_pow < off_thr || r->mf_pow < 0.1f * r->ref_pow;
        r->carrier_off_count = lost ? r->carrier_off_count + 1 : 0;
        if (r->carrier_off_count > 128) {
            r->carrier = false;
            r->carrier_on_count = 0;
            r->noise_pow = r->mf_pow;
        }
        float target = sqrtf(AGC_TARGET / (r->mf_pow + 1.0f));
        if (r->agc_fast > 0) {
            r->agc_fast--;
            r->agc_gain += (target - r->agc_gain) * (1.0f / 32.0f);
        } else {
            r->agc_gain += (target - r->agc_gain) * (1.0f / 2048.0f);
        }
    }
    y = cf_scale(y, r->agc_gain);

    /* Initial symbol timing (Oerder & Meyr square-law estimator).
     * |y|^2 has a spectral line at the baud rate whose phase marks the
     * symbol centres. 12 symbols are enough to start close to the right
     * instant instead of letting the Gardner loop crawl out of a mid-symbol
     * start, which can eat most of the 100 ms S1 signal. */
    if (r->carrier && r->tacq_n >= 0) {
        const float sps = (float)DCM_FS / BAUD;
        uint32_t ph = (uint32_t)(int64_t)((float)r->tacq_n / sps * 4294967296.0f);
        float py = cf_pow(y);
        r->tacq.re += py * dsp_cos(ph);
        r->tacq.im -= py * dsp_sin(ph);
        if (++r->tacq_n >= TACQ_SAMPLES) {
            float tau0 = -atan2f(r->tacq.im, r->tacq.re) * sps / (2.0f * DCM_PI);
            float newest = (float)(TACQ_SAMPLES - 1);
            float tn = tau0;
            while (tn < newest) tn += sps;          /* first symbol centre at or after now */
            r->tnext = tn - newest;                 /* relative to the newest sample */
            r->half = 0;                            /* that strobe is a symbol sample */
            r->tacq_n = -1;
        }
    }

    /* cubic Lagrange interpolation at the half-symbol instants */
    r->y[0] = r->y[1]; r->y[1] = r->y[2]; r->y[2] = r->y[3]; r->y[3] = y;
    r->tnext -= 1.0f;
    if (r->tnext < -1.0f) {
        float mu = r->tnext + 2.0f;
        cf_t y0 = r->y[0], y1 = r->y[1], y2 = r->y[2], y3 = r->y[3], v;
        float c1r = -y0.re / 3 - y1.re / 2 + y2.re - y3.re / 6, c1i = -y0.im / 3 - y1.im / 2 + y2.im - y3.im / 6;
        float c2r = y0.re / 2 - y1.re + y2.re / 2,              c2i = y0.im / 2 - y1.im + y2.im / 2;
        float c3r = -y0.re / 6 + y1.re / 2 - y2.re / 2 + y3.re / 6, c3i = -y0.im / 6 + y1.im / 2 - y2.im / 2 + y3.im / 6;
        v.re = ((c3r * mu + c2r) * mu + c1r) * mu + y1.re;
        v.im = ((c3i * mu + c2i) * mu + c1i) * mu + y1.im;
        r->tnext += TH;
        rx_half_sample(m, v);
    }
}

/* ================================ handshake ================================ */

static int ms_sym(int ms) { return (ms * BAUD + 500) / 1000; }

static void set_state(v22_t *m, v22_state_t s, int timer_symbols)
{
    m->state = s;
    m->timer = timer_symbols;
    v22_tx_t *t = &m->tx;
    switch (s) {
    case V22_ANS_TONE: t->mode = TXM_ANS; break;
    case V22_USB1:     t->mode = TXM_USB1; t->rate = 1200; break;
    case V22_S1:       t->mode = TXM_S1; t->rate = 1200; break;
    case V22_SB1_1200: t->mode = TXM_SB1; t->rate = 1200; break;
    case V22_SB1_2400: t->mode = TXM_SB1; t->rate = 2400; break;
    case V22_DATA:     t->mode = TXM_DATA; break;
    default:           t->mode = TXM_SILENCE; break;
    }
    if (m->cfg.status) m->cfg.status(m->cfg.user, s, s == V22_DATA ? m->rate : 0);
}

static void enter_data(v22_t *m, int rate)
{
    m->rate = rate;
    m->rx.rate = rate;
    m->tx.rate = rate;
    set_state(m, V22_DATA, 0);
}

/* S1 detected: >= 14 symbols (23 ms) of alternating 00/11 (S1 itself lasts 100 ms). SPEC-CHECK */
#define S1_DETECT 14   /* false alarm on random data ~ 4^-14 per symbol */
static bool s1_detected(v22_rx_t *r) { return r->s1_count >= S1_DETECT; }

static void track_far_s1(v22_t *m)
{
    v22_rx_t *r = &m->rx;
    if (m->cfg.max_rate < 2400) return;
    if (s1_detected(r)) { m->far_v22bis = true; m->after_s1_symbols = 0; }
    if (m->far_v22bis && !m->s1_seen_and_ended && r->s1_count == 0) {
        if (++m->after_s1_symbols >= 4) {
            m->s1_seen_and_ended = true;
            r->slicer16 = true;          /* far end will move to 16-point after this */
            m->after_s1_symbols = 0;
        }
    }
}

static void state_tick(v22_t *m)
{
    v22_rx_t *r = &m->rx;
    m->elapsed++;
    if (m->state != V22_DATA && m->state != V22_IDLE && m->state != V22_FAILED &&
        m->elapsed > ms_sym(m->cfg.handshake_timeout_ms)) {
        set_state(m, V22_FAILED, 0);
        return;
    }

    switch (m->state) {
    /* ---------- answer side ---------- */
    case V22_ANS_TONE:
        if (--m->timer <= 0) set_state(m, V22_ANS_GAP, ms_sym(75));
        break;
    case V22_ANS_GAP:
        if (--m->timer <= 0) set_state(m, V22_USB1, 0);
        break;
    case V22_USB1:
        if (m->cfg.max_rate >= 2400 && s1_detected(r)) {
            m->far_v22bis = true;
            set_state(m, V22_S1, ms_sym(100));
        } else if (r->ones_a >= 160) {       /* V.22 caller (or we are limited to 1200) */
            m->sb1_seen = true;
            set_state(m, V22_SB1_1200, ms_sym(765));
        }
        break;

    /* ---------- call side ---------- */
    case V22_WAIT_ANS:
        if (r->ansdet.hits >= 10 || r->usb1_count >= 20) set_state(m, V22_WAIT_USB1, 0);
        break;
    case V22_WAIT_USB1:
        if (r->usb1_count >= ms_sym(155)) set_state(m, V22_CALL_DELAY, ms_sym(456));
        break;
    case V22_CALL_DELAY:
        if (--m->timer <= 0) set_state(m, m->cfg.max_rate >= 2400 ? V22_S1 : V22_SB1_1200, ms_sym(100));
        break;

    /* ---------- shared ---------- */
    case V22_S1:
        track_far_s1(m);
        if (--m->timer <= 0) set_state(m, V22_SB1_1200, ms_sym(500));
        break;
    case V22_SB1_1200:
        track_far_s1(m);
        if (m->timer > 0) m->timer--;
        if (m->far_v22bis) {
            if (m->cfg.role == V22_ANSWER) {
                if (m->timer <= 0) set_state(m, V22_SB1_2400, ms_sym(200));
            } else if (m->s1_seen_and_ended) {
                /* caller: 500 ms of SB1 at 1200 after the answerer's S1 ended */
                if (++m->after_s1_symbols >= ms_sym(500)) set_state(m, V22_SB1_2400, ms_sym(200));
            }
        } else if (m->cfg.role == V22_ANSWER) {
            /* SPEC-CHECK V.22 6.3.1: answerer sends SB1 for 765 ms, then data */
            if (m->timer <= 0 && m->sb1_seen) enter_data(m, 1200);
        } else {
            /* SPEC-CHECK V.22: caller detects SB1 for 270 ms, waits 765 ms, then data */
            if (!m->sb1_seen && r->ones_a >= 2 * ms_sym(270)) {
                m->sb1_seen = true;
                m->after_s1_symbols = 0;
            }
            if (m->sb1_seen && ++m->after_s1_symbols >= ms_sym(765)) enter_data(m, 1200);
        }
        break;
    case V22_SB1_2400:
        if (r->ones_b >= 32) r->rate = 2400;
        if (m->timer > 0) m->timer--;
        if (m->timer <= 0 && r->rate == 2400) enter_data(m, 2400);
        break;
    default:
        break;
    }
}

/* ================================ public ================================ */

void v22_init(v22_t *m, const v22_config_t *cfg)
{
    build_tables();
    memset(m, 0, sizeof(*m));
    m->cfg = *cfg;
    if (m->cfg.max_rate != 1200) m->cfg.max_rate = 2400;
    if (m->cfg.ans_tone_ms <= 0) m->cfg.ans_tone_ms = 3300;
    if (m->cfg.handshake_timeout_ms <= 0) m->cfg.handshake_timeout_ms = 20000;
    tx_init(&m->tx, &m->cfg);
    rx_init(&m->rx, &m->cfg);
    m->state = V22_IDLE;
}

void v22_start(v22_t *m)
{
    tx_init(&m->tx, &m->cfg);
    rx_init(&m->rx, &m->cfg);
    m->elapsed = 0;
    m->far_v22bis = m->s1_seen_and_ended = m->sb1_seen = false;
    m->after_s1_symbols = 0;
    m->rate = 0;
    if (m->cfg.role == V22_ANSWER) set_state(m, V22_ANS_TONE, ms_sym(m->cfg.ans_tone_ms));
    else set_state(m, V22_WAIT_ANS, 0);
}

void v22_start_after_ans(v22_t *m, int gap_ms)
{
    v22_start(m);
    if (m->cfg.role == V22_ANSWER) set_state(m, V22_ANS_GAP, ms_sym(gap_ms > 0 ? gap_ms : 75));
}

void v22_stop(v22_t *m)
{
    set_state(m, V22_IDLE, 0);
}

void v22_process(v22_t *m, const int16_t *rx, int16_t *tx, int n)
{
    for (int i = 0; i < n; i++) {
        if (m->state == V22_IDLE) {
            tx[i] = 0;
            continue;
        }
        rx_sample(m, (float)rx[i]);
        tx[i] = dsp_sat16(tx_sample(m));
    }
}
