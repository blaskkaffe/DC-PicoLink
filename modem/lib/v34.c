/*
 * dcmodem - ITU-T V.34 modem, first stage (2400 baud both ways). See v34.h.
 *
 * Timing is kept in 8 kHz samples. Phase 2 signals are generated per sample; from phase 3 on
 * the transmitter works in symbols (2400/s, 3 1/3 samples each, RRC 25 % on a 24 kHz grid as
 * in v32bis.c) and the receiver reuses the V.32bis structure: echo canceller, mix to baseband,
 * RRC matched filter, square-law timing acquisition then Gardner, T/2 equalizer, carrier PLL.
 *
 * SPEC-CHECK items (read from the V.34 PDF without its figures, or chosen by us):
 *  - S and S-bar points (alternating 0/90 and 180/270 degrees), PP formula, J/J' patterns,
 *    TRN/J/MP bit mapping and differential encoding (clause 10.1), as read from the text
 *  - the 40 ms +-1 reversal answer time is kept to about +-3 ms (5 ms detector blocks)
 *  - lengths we chose: TRN 1 s in phase 3 (echo canceller), 500 ms in phase 4; L2 analysis 400 ms
 *  - rate from the training MSE: thresholds of our own (rate_for_snr)
 */
#include "v34.h"
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define FS          8000
#define MS(x)       ((long)(x) * FS / 1000)
#define PP_ALIGN    12                            /* PP symbols used to align PP */
float v34_ec_mu_data = 0.00002f;                    /* echo canceller step in data mode (tests may change it): the far signal is noise to its adaptation, 0.0005 cost 4-5 dB of MSE in 20 s */
float v34_eq_mu_data = 0.02f;                       /* equalizer step in data mode (tests may change it) */
#define AGC_TARGET  2.0f                          /* power of point 0 = (1,1) */

/* Symbol rates: index 0..5 = 2400, 2743, 2800, 3000, 3200, 3429 baud. Every one of them has a
 * whole number of 8 kHz samples in a whole number of "grid units": a symbol is geo_sym units,
 * a sample geo_smp units (2400 baud: 10 and 3, the 24 kHz grid of v32bis.c). */
#define NSR         6
static const int geo_sym[NSR] = { 10, 35, 20, 8, 5, 7 };
static const int geo_smp[NSR] = { 3, 12, 7, 3, 2, 3 };
static const int mf_taps_of[NSR] = { 53, 97, 97, 97, 97, 97 };
#define TX_TAB_MAX  (35 * V34_TX_SPAN)
#define IP_PHASES   128                           /* receive interpolator: IP_TAPS taps, IP_PHASES fractions */
#define IP_TAPS     16

/* steps */
enum {
    /* answer, phase 2 */
    A2_SIL = 1, A2_INFO0, A2_TONE, A2_REV1, A2_REV1_DONE, A2_REV2, A2_L1, A2_L2, A2_TONE2, A2_TONE2_REV,
    A2_SIL2, A2_RXL, A2_TONE3, A2_INFO1,
    /* call, phase 2 */
    C2_SIL, C2_INFO0, C2_TONE, C2_TONE_REV_WAIT, C2_TONE_REV, C2_SIL2, C2_RXL, C2_TONE2, C2_TONE2_REV_WAIT,
    C2_TONE2_REV, C2_L1, C2_L2, C2_INFO1, C2_SIL3,
    /* phase 3 */
    P3_SIL, P3_TX, P3_J, P3_WAIT, P3_RX,
    /* phase 4 */
    P4_TX, P4_MP, P4_E, P4_B1,
    /* data */
    D_RUN
};

/* what the transmitter sends */
enum { TK_SIL = 0, TK_INFO, TK_TONE, TK_LP, TK_S, TK_SBAR, TK_PP, TK_TRN, TK_J, TK_JD, TK_MP, TK_E, TK_B1, TK_DATA };
/* what the receiver expects */
enum { RX_OFF = 0, RX_WAIT_S, RX_S, RX_PP, RX_TRN, RX_J, RX_MP, RX_DATA };

static float tx_pulse[NSR][2][TX_TAB_MAX], rx_mf[NSR][2][V34_MF_TAPS], tx_cal[NSR][2], lp_tab[160];
static float ip_tab[IP_PHASES + 1][IP_TAPS];
static float lp_rms;
static bool tables_ready;

/* L1/L2: cosines every 150 Hz, 150..3750 Hz, without 900/1200/1800/2400; phase 180 at these */
static const int lp_180[] = { 300, 1650, 2250, 2700, 3000, 3150, 3300, 3450 };
static bool lp_used(int f) { return f != 900 && f != 1200 && f != 1800 && f != 2400; }

/* excess bandwidth of our transmit (and receive) filter: 25 % where the band allows it; at the
 * high symbol rates it must stay between about 60 Hz and 3900 Hz around the carrier around the carrier */
static float rolloff(int s, bool hi)
{
    float b = v34_baud(s), fc = v34_carrier(s, hi), a = 0.25f;
    float lo = (fc - 60.0f) / (b / 2.0f) - 1.0f, up = (3900.0f - fc) / (b / 2.0f) - 1.0f;
    if (lo < a) a = lo;
    if (up < a) a = up;
    return a < 0.05f ? 0.05f : a;
}

static cf_t pt_rot(int label, int cw);

static void build_tables(void)
{
    if (tables_ready) return;
    dsp_init();
    v34_tables_init();
    for (int sr = 0; sr < NSR; sr++)
        for (int hi = 0; hi < 2; hi++) {
            float a = rolloff(sr, hi);
            int tab = geo_sym[sr] * V34_TX_SPAN;
            for (int i = 0; i < tab; i++) tx_pulse[sr][hi][i] = dsp_rrc((float)(i - tab / 2) / (float)geo_sym[sr], a);
            const float sps = (float)FS / v34_baud(sr);
            const int taps = mf_taps_of[sr];
            float sum = 0;
            for (int i = 0; i < taps; i++) { rx_mf[sr][hi][i] = dsp_rrc((float)(i - taps / 2) / sps, sr == 0 ? 0.5f : a); sum += rx_mf[sr][hi][i]; }
            for (int i = 0; i < taps; i++) rx_mf[sr][hi][i] *= 2.0f / sum;
            /* rms of random 4-point symbols through the modulator at unit gain */
            cf_t sym[V34_TX_SPAN] = { 0 };
            int head = 0, u = 0;
            uint32_t ph = 0, inc = (uint32_t)((double)v34_carrier(sr, hi) / FS * 4294967296.0);
            double e = 0;
            uint32_t r = 1;
            for (int n = 0; n < 6000; n++) {
                u += geo_smp[sr];
                if (u >= geo_sym[sr]) { u -= geo_sym[sr]; head = (head + 1) % V34_TX_SPAN; r = r * 1103515245u + 12345u; sym[head] = pt_rot(0, (int)(r >> 20) & 3); }
                float re = 0, im = 0;
                int k = head;
                for (int j = 0; j < V34_TX_SPAN; j++) { float h = tx_pulse[sr][hi][u + geo_sym[sr] * j]; re += sym[k].re * h; im += sym[k].im * h; k = k == 0 ? V34_TX_SPAN - 1 : k - 1; }
                float y = re * dsp_cos(ph) - im * dsp_sin(ph);
                ph += inc;
                if (n > 200) e += (double)y * y;
            }
            tx_cal[sr][hi] = (float)sqrt(e / 5799.0);
        }
    /* receive interpolator: Blackman-windowed sinc, target between taps IP_TAPS/2-1 and IP_TAPS/2 */
    for (int p = 0; p <= IP_PHASES; p++) {
        float mu = (float)p / IP_PHASES, sum = 0;
        for (int k = 0; k < IP_TAPS; k++) {
            float t = (float)k - (float)(IP_TAPS / 2 - 1) - mu;               /* distance from the target */
            float x = DCM_PI * t;
            float sinc = fabsf(t) < 1e-6f ? 1.0f : sinf(x) / x;
            float w = 0.42f + 0.5f * cosf(DCM_PI * t / (float)(IP_TAPS / 2)) + 0.08f * cosf(2.0f * DCM_PI * t / (float)(IP_TAPS / 2));
            ip_tab[p][k] = sinc * w;
            sum += ip_tab[p][k];
        }
        for (int k = 0; k < IP_TAPS; k++) ip_tab[p][k] /= sum;
    }
    double e = 0;
    for (int n = 0; n < 160; n++) {
        float v = 0;
        for (int f = 150; f <= 3750; f += 150) {
            if (!lp_used(f)) continue;
            float ph = 0;
            for (unsigned k = 0; k < sizeof lp_180 / sizeof lp_180[0]; k++) if (lp_180[k] == f) ph = DCM_PI;
            v += cosf(2.0f * DCM_PI * (float)f * (float)n / FS + ph);
        }
        lp_tab[n] = v;
        e += (double)v * v;
    }
    lp_rms = (float)sqrt(e / 160.0);
    tables_ready = true;
}

const char *v34_state_name(v34_state_t s)
{
    static const char *n[] = { "IDLE", "PHASE2", "PHASE3", "PHASE4", "DATA", "FAILED" };
    return (unsigned)s < 6 ? n[s] : "?";
}

static void logf_(v34_t *m, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#include <stdarg.h>
static void logf_(v34_t *m, const char *fmt, ...)
{
    if (!m->cfg.log) return;
    char b[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    m->cfg.log(m->cfg.user, b);
}

static void set_state(v34_t *m, v34_state_t s)
{
    m->state = s;
    if (m->cfg.status) m->cfg.status(m->cfg.user, s, s == V34_DATA ? m->rate : 0);
}

static void step(v34_t *m, int s) { m->step = s; m->t = 0; }

static void fail(v34_t *m, const char *why)
{
    snprintf(m->why, sizeof m->why, "%s", why);
    logf_(m, "V.34 failed: %s", why);
    m->tx_qam = false;
    m->tx_kind = TK_SIL;
    set_state(m, V34_FAILED);
}

static bool answerer(const v34_t *m) { return m->cfg.role == V34_ANSWER; }

/* ================================ phase 2 transmit ================================ */

static int info_get_bit(void *u)
{
    v34_t *m = u;
    if (m->ipos < m->inbits) return m->ibits[m->ipos++];
    return 1;
}

/* ---- symbol rate negotiation ---- */

/* we can use symbol rate s: the configured rate range reaches it (and our mask, if any, allows it) */
static bool sr_ours(const v34_t *m, int s)
{
    if (s == 0) return true;
    if (!(((m->cfg.baud_mask ? m->cfg.baud_mask : V34_BAUD_DEFAULT) | 1) & (1 << s))) return false;
    return v34_symbol_rate_max(s) >= m->cfg.min_rate && v34_symbol_rate_min(s) <= m->cfg.max_rate;
}

/* the far end's INFO0 allows symbol rate s with this carrier */
static bool sr_far(const v34_t *m, int s, bool hi)
{
    const v34_info0_t *f = &m->far_info0;
    switch (s) {
    case 0: return true;
    case 1: return f->r2743;
    case 2: return f->r2800;
    case 3: return hi ? f->r3000_high : f->r3000_low;
    case 4: return hi ? f->r3200_high : f->r3200_low;
    default: return f->r3429 && f->allow_3429;
    }
}

static void send_info(v34_t *m, int kind)
{
    if (kind == 0) {
        v34_info0_t i0;
        memset(&i0, 0, sizeof i0);
        i0.r2743 = sr_ours(m, 1);
        i0.r2800 = sr_ours(m, 2);
        i0.r3000_low = i0.r3000_high = sr_ours(m, 3);
        i0.r3200_low = i0.r3200_high = sr_ours(m, 4);
        i0.r3429 = i0.allow_3429 = sr_ours(m, 5);
        i0.max_rate_diff = 0;             /* the same symbol rate both ways */
        i0.ack = m->info0_ok;
        m->inbits = v34_info0_build(&i0, m->ibits);
    } else if (kind == 1) {
        m->inbits = v34_info1c_build(&m->info1c, m->ibits);
    } else {
        m->inbits = v34_info1a_build(&m->info1a, m->ibits);
    }
    /* 24 ones ahead (the frame's own fill is only 4 ones, too short for a receiver to lock its
     * bit timing) and 4 after, so the last bits leave the pulse shaper before the tone starts */
    memmove(m->ibits + 24, m->ibits, (size_t)m->inbits);
    memset(m->ibits, 1, 24);
    m->inbits += 24;
    memset(m->ibits + m->inbits, 1, 4);
    m->inbits += 4;
    m->ipos = 0;
    dpsk_tx_init(&m->itx, answerer(m) ? 2400.0f : 1200.0f, m->cfg.tx_dbfs, info_get_bit, m);
    m->tx_kind = TK_INFO;
}

static void send_tone(v34_t *m)
{
    m->tx_kind = TK_TONE;
    m->tone_sign = 1.0f;
}

static float p2_sample(v34_t *m)
{
    float y = 0;
    bool guard = answerer(m) && (m->tx_kind == TK_INFO || m->tx_kind == TK_TONE);
    switch (m->tx_kind) {
    case TK_INFO: y = dpsk_tx_sample(&m->itx); break;
    case TK_TONE: y = m->tone_sign * m->tone_gain * dsp_cos(m->tone_ph); break;
    case TK_LP:
        y = lp_tab[m->lp_n % 160] * m->lp_gain * (m->lp_n < MS(160) ? 2.0f : 1.0f);   /* L1 6 dB above L2 */
        m->lp_n++;
        break;
    default: break;
    }
    m->tone_ph += m->tone_inc;
    if (guard) y += m->guard_gain * dsp_cos(m->guard_ph);
    m->guard_ph += m->guard_inc;
    return y;
}

/* ================================ phase 2 receive ================================ */

static void info_put_bit(void *u, int bit)
{
    v34_t *m = u;
    if (!v34_info_rx_bit(&m->inf, bit)) return;
    if (m->inf.expect == V34_INFO0) {
        v34_info0_parse(m->inf.bits, &m->far_info0);
        if (!m->info0_ok) logf_(m, "INFO0 received");
        m->info0_ok = true;
    } else if (m->inf.expect == V34_INFO1C) {
        v34_info1c_parse(m->inf.bits, &m->info1c);
        m->info1_ok = true;
        char b[96];
        int n = 0;
        for (int sr = 0; sr < NSR; sr++) n += snprintf(b + n, sizeof b - (size_t)n, "%s%d", sr ? " " : "", m->info1c.rate[sr].max_rate * 2400);
        logf_(m, "INFO1c received: up to %s bit/s at the six symbol rates", b);
    } else {
        v34_info1a_parse(m->inf.bits, &m->info1a);
        m->info1_ok = true;
        logf_(m, "INFO1a received: symbol rate index %d/%d, %s carrier, max %d bit/s", m->info1a.rate_a_to_c, m->info1a.rate_c_to_a,
              m->info1a.high_carrier ? "high" : "low", m->info1a.max_rate * 2400);
    }
}

/* far tone (B at the answerer, A at the caller): presence and phase reversals in 5 ms blocks */
static void tone_detect(v34_t *m, float x)
{
    float ft = answerer(m) ? 1200.0f : 2400.0f;
    uint32_t ph = (uint32_t)(int64_t)(ft / FS * (float)m->det_n * 4294967296.0f);
    uint32_t phn = (uint32_t)(int64_t)((ft + 400.0f) / FS * (float)m->det_n * 4294967296.0f);
    m->det_re += x * dsp_cos(ph);
    m->det_im -= x * dsp_sin(ph);
    m->noise_re += x * dsp_cos(phn);
    m->noise_im -= x * dsp_sin(phn);
    m->det_e += x * x;
    if (++m->det_n < 40) return;
    cf_t z = cf_make(m->det_re, m->det_im);
    float p = cf_pow(z) * (2.0f / 40.0f) / 40.0f, pn = (m->noise_re * m->noise_re + m->noise_im * m->noise_im) * (2.0f / 40.0f) / 40.0f;
    float e = m->det_e / 40.0f;
    /* the tone against a neighbouring bin (our own tone and guard tone fall on other bins of the
     * 40-sample block: without a hybrid they come back as loud as the far tone) */
    bool on = p > 0.02f * e && p > 8.0f * pn && p > 2000.0f;
    /* a reversal makes the block it falls in weak: compare with the last good block, and let
     * one weak block pass without losing the tone */
    if (on && m->tone_blocks > 2 && m->tone_miss <= 1) {
        cf_t c = cf_mulconj(z, m->det_prev);
        if (c.re < -0.5f * sqrtf(cf_pow(z) * cf_pow(m->det_prev))) {
            m->reversal = true;
            if (m->rev_count < 3) m->rev_at[m->rev_count] = m->elapsed - (m->tone_miss ? 40 : 20);
            m->rev_count++;
        }
    }
    if (on) { m->tone_blocks++; m->tone_miss = 0; m->det_prev = z; }
    else if (++m->tone_miss > 1) m->tone_blocks = 0;
    m->tone_on = m->tone_blocks >= 4;
    m->det_re = m->det_im = m->det_e = m->noise_re = m->noise_im = 0;
    m->det_n = 0;
}

/* tone presence while L1/L2 is on the line: 160-sample blocks are orthogonal to L1/L2 */
static bool lp_tone_detect(v34_t *m, float x)
{
    float ft = answerer(m) ? 1200.0f : 2400.0f;
    uint32_t ph = (uint32_t)(int64_t)(ft / FS * (float)m->lp_det_n * 4294967296.0f);
    uint32_t phn = (uint32_t)(int64_t)((ft + 75.0f) / FS * (float)m->lp_det_n * 4294967296.0f);   /* between L2 tones */
    m->lp_det_re += x * dsp_cos(ph);
    m->lp_det_im -= x * dsp_sin(ph);
    float nr = x * dsp_cos(phn), ni = x * dsp_sin(phn);
    m->lp_noise += nr * nr + ni * ni;                 /* crude; only the ratio matters */
    if (++m->lp_det_n < 160) return m->lp_det_hits >= 2;
    float p = (m->lp_det_re * m->lp_det_re + m->lp_det_im * m->lp_det_im) / 160.0f;
    float pn = m->lp_noise / 160.0f;
    m->lp_det_hits = (p > 4.0f * pn && p > 4.0e5f) ? m->lp_det_hits + 1 : 0;
    m->lp_det_re = m->lp_det_im = m->lp_noise = 0;
    m->lp_det_n = 0;
    (void)m;
    return m->lp_det_hits >= 2;
}

/* L1/L2 analysis: DFT bins at 150 Hz multiples over 160-sample windows */
static void lp_analyse_sample(v34_t *m, float x)
{
    m->lpa_buf[m->lpa_n++] = x;
    if (m->lpa_n < 160) return;
    m->lpa_n = 0;
    for (int i = 1; i <= 25; i++) {
        float re = 0, im = 0;
        for (int n = 0; n < 160; n++) {
            uint32_t ph = (uint32_t)(int64_t)((float)(3 * i * n) / 160.0f * 4294967296.0f);
            re += m->lpa_buf[n] * dsp_cos(ph);
            im -= m->lpa_buf[n] * dsp_sin(ph);
        }
        m->lp_acc[i][0] += re;
        m->lp_acc[i][1] += im;
        m->lp_pow[i] += re * re + im * im;          /* sum |X|^2 */
        /* noise from the second difference of the window values: it cancels a tone that turns
         * slowly (a clock offset of 100 ppm turns 3 kHz by 0.75 rad in 400 ms), where the
         * variance around the mean would count that as noise. Noise adds 6 sigma^2. */
        if (m->lp_windows >= 2) {
            float dr = re - 2.0f * m->lp_x1[i].re + m->lp_x2[i].re, di = im - 2.0f * m->lp_x1[i].im + m->lp_x2[i].im;
            m->lp_var[i] += dr * dr + di * di;
        }
        m->lp_x2[i] = m->lp_x1[i];
        m->lp_x1[i] = cf_make(re, im);
    }
    m->lp_windows++;
}

/* Highest V.34 rate at symbol rate s that a data-mode SNR (dB) supports with our margin: the
 * constellation needs 3 dB per bit per symbol, and 10 dB on top keeps the data mode MSE about
 * 11 dB below point 0 of the data grid, where the Viterbi makes no errors. 0 = unusable. */
static float snr_margin_db = 10.0f;
static int rate_for_snr(float snr, int s)
{
    float bits = (snr - snr_margin_db) / 3.0f;
    int r = (int)(bits * v34_baud(s) / 2400.0f) * 2400;
    if (r > v34_symbol_rate_max(s)) r = v34_symbol_rate_max(s);
    return r < v34_symbol_rate_min(s) ? 0 : r;
}

/* Line probe, per symbol rate: the SNR of the tones in the band a symbol rate and carrier would
 * use (harmonic mean over the tones, so a weak part of the band counts), referred to the data
 * signal: the same transmit power spread over the band instead of 21 tones of 50 Hz bins, and
 * the noise of the whole band. At 2400 baud it equals lp_snr's mean, which the margin above was
 * calibrated with. */
static float lp_band_snr(const v34_t *m, int s, bool hi)
{
    if (m->lp_windows < 3) return 0;
    const float fc = v34_carrier(s, hi), half = v34_baud(s) / 2.0f, w = (float)m->lp_windows;
    float inv = 0;
    int n = 0;
    for (int i = 1; i <= 25; i++) {
        float f = 150.0f * (float)i;
        if (!lp_used(150 * i) || f < fc - half - 100.0f || f > fc + half + 100.0f) continue;
        float var = m->lp_var[i] / (6.0f * (w - 2.0f));
        float sig = m->lp_pow[i] / w - var;
        float snr = (var > 0 && sig > 0) ? sig / var : 1e6f;
        if (snr > 1e6f) snr = 1e6f;
        if (snr < 1e-3f) snr = 1e-3f;
        inv += 1.0f / snr;
        n++;
    }
    if (n == 0) return 0;
    float snr_db = 10.0f * log10f((float)n / inv);
    if (snr_db > 60.0f) snr_db = 60.0f;
    return snr_db - 10.0f * log10f(v34_baud(s) / 2400.0f);
}

/* 3429 baud uses the whole line from about 60 Hz to 3860 Hz and only trains on a line that is flat
 * to its edges (a high-pass above ~100 Hz made the carrier loop fail in simulation): the tones in
 * the band must be within 1.5 dB of the mean level of the middle of the band */
static bool lp_flat(const v34_t *m, int s, bool hi)
{
    const float fc = v34_carrier(s, hi), half = v34_baud(s) / 2.0f, w = (float)m->lp_windows;
    float lv[26], mid = 0;
    int nm = 0;
    for (int i = 1; i <= 25; i++) {
        float var = m->lp_var[i] / (6.0f * (w - 2.0f));
        lv[i] = m->lp_pow[i] / w - var;
        float f = 150.0f * (float)i;
        if (lp_used(150 * i) && f > fc - half / 2 && f < fc + half / 2) { mid += lv[i]; nm++; }
    }
    if (nm == 0 || mid <= 0) return false;
    mid /= (float)nm;
    for (int i = 1; i <= 25; i++) {
        float f = 150.0f * (float)i;
        if (!lp_used(150 * i) || f < fc - half - 100.0f || f > fc + half + 100.0f) continue;
        if (lv[i] < mid * 0.7f) return false;
    }
    return true;
}

/* per symbol rate: what the probe says we can receive, and with which carrier */
static void probe_caps(v34_t *m)
{
    for (int s = 0; s < NSR; s++) {
        m->cap[s] = 0;
        m->cap_hi[s] = true;
        if (!sr_ours(m, s)) continue;
        for (int hi = 1; hi >= 0; hi--) {
            if (hi == 0 && v34_carrier(s, false) == v34_carrier(s, true)) continue;
            if (!sr_far(m, s, hi)) continue;
            int r = rate_for_snr(lp_band_snr(m, s, hi), s);
            if (s == 5 && !lp_flat(m, s, hi)) r = 0;
            if (r > m->cfg.max_rate) r = m->cfg.max_rate / 2400 * 2400;
            if (r > m->cap[s]) { m->cap[s] = r; m->cap_hi[s] = hi; }
        }
    }
}

static void log_caps(v34_t *m)
{
    char b[96];
    int n = 0;
    for (int s = 0; s < NSR; s++) n += snprintf(b + n, sizeof b - (size_t)n, "%s%d", s ? " " : "", m->cap[s]);
    logf_(m, "line probe: up to %s bit/s at 2400 2743 2800 3000 3200 3429 baud", b);
}

/* ================================ QAM transmitter ================================ */

static cf_t pt_rot(int label, int cw)
{
    int x = v34_qsc[label][0], y = v34_qsc[label][1];
    for (int i = 0; i < (cw & 3); i++) { int t = x; x = y; y = -t; }
    return cf_make((float)x, (float)y);
}

static cf_t pp_point(int i)
{
    int k = i / 4, I = i % 4;
    float a = (k % 3 == 1) ? DCM_PI * (float)(k * I + 4) / 6.0f : DCM_PI * (float)(k * I) / 6.0f;
    float r = sqrtf(2.0f);                          /* same power as point 0 */
    return cf_make(r * cosf(a), r * sinf(a));
}

static const char *const j_pat[2] = { "0000100110010001", "0000110110010001" };
static const char *const jd_pat = "1111100110010001";

static void load_bits(v34_t *m, const char *pat, int repeat)
{
    m->tx_nbits = (int)strlen(pat);
    for (int i = 0; i < m->tx_nbits; i++) m->tx_bits[i] = (uint8_t)(pat[i] - '0');
    m->tx_bitpos = 0;
    m->tx_repeat = repeat;
}

static int tx_next_bit(v34_t *m)
{
    if (m->tx_bitpos >= m->tx_nbits) {
        if (m->tx_repeat) m->tx_bitpos = 0;
        else return 1;
    }
    return m->tx_bits[m->tx_bitpos++];
}

static void put_bits(uint8_t *b, int *n, uint32_t v, int nb)
{
    for (int i = 0; i < nb; i++) b[(*n)++] = (uint8_t)((v >> i) & 1);
}

/* data rates at the symbol rates in use (phase 3 on) */
static int max_rate_ours(const v34_t *m)
{
    int r = m->cfg.max_rate;
    if (r > v34_symbol_rate_max(m->s_tx)) r = v34_symbol_rate_max(m->s_tx);
    if (r > v34_symbol_rate_max(m->s_rx)) r = v34_symbol_rate_max(m->s_rx);
    return r;
}

static bool rate_ok(const v34_t *m, int r)
{
    return r >= m->cfg.min_rate && r <= max_rate_ours(m) && r >= v34_symbol_rate_min(m->s_tx) && r >= v34_symbol_rate_min(m->s_rx);
}

static int rate_mask_ours(const v34_t *m)
{
    int mask = 0;
    for (int r = 2400; r <= 33600; r += 2400)
        if (rate_ok(m, r)) mask |= 1 << (r / 2400 - 1);
    return mask;
}

static void build_mp(v34_t *m)
{
    uint8_t *b = m->tx_bits;
    int n = 0;
    /* phase 3 TRN arrives while our transmitter is quiet; the far end's phase 4 TRN overlaps
     * ours, so its MSE also holds what our echo canceller leaves, as in data mode */
    float mse = m->train_mse;
    if (m->p4_n > 200 && m->p4_mse > mse) mse = m->p4_mse;
    int rx_max = rate_for_snr(10.0f * log10f(AGC_TARGET / (mse + 1e-9f)), m->s_rx);
    if (rx_max > max_rate_ours(m)) rx_max = max_rate_ours(m);
    if (!m->my_ca) logf_(m, "training: MSE %.1f dB below point 0 (%.1f dB with both sending), offer up to %d bit/s",
                         (double)(10.0f * log10f(AGC_TARGET / (m->train_mse + 1e-9f))),
                         (double)(10.0f * log10f(AGC_TARGET / (m->p4_mse + 1e-9f))), rx_max);
    if (rx_max < v34_symbol_rate_min(m->s_rx)) rx_max = v34_symbol_rate_min(m->s_rx);
    int tx_max = max_rate_ours(m);
    if (m->my_ca) { rx_max = answerer(m) ? m->my_ca : m->my_ac; }   /* the same values in every MP */
    int ca = answerer(m) ? rx_max : tx_max, ac = answerer(m) ? tx_max : rx_max;
    m->my_ca = ca;
    m->my_ac = ac;
    put_bits(b, &n, 0x1FFFF, 17);                   /* frame sync */
    put_bits(b, &n, 0, 1);                          /* start */
    int crc_from = n;
    put_bits(b, &n, 0, 1);                          /* type 0 */
    put_bits(b, &n, 0, 1);                          /* reserved */
    put_bits(b, &n, (uint32_t)(ca / 2400), 4);
    put_bits(b, &n, (uint32_t)(ac / 2400), 4);
    put_bits(b, &n, 0, 1);                          /* no auxiliary channel */
    put_bits(b, &n, 0, 2);                          /* far transmitter: 16-state code */
    put_bits(b, &n, 0, 1);                          /* no non-linear encoding */
    put_bits(b, &n, 0, 1);                          /* minimum constellation */
    put_bits(b, &n, m->mp_acked_tx ? 1 : 0, 1);     /* acknowledge */
    put_bits(b, &n, 0, 1);                          /* start */
    put_bits(b, &n, (uint32_t)rate_mask_ours(m), 14);   /* bits 35-48: 2400 .. 33600 */
    put_bits(b, &n, 0, 1);                          /* reserved */
    put_bits(b, &n, 0, 1);                          /* symmetric */
    put_bits(b, &n, 0, 1);                          /* start */
    put_bits(b, &n, 0, 16);                         /* reserved */
    put_bits(b, &n, 0, 1);                          /* start */
    /* CRC over the information bits: everything after the first start bit, start bits excluded */
    uint8_t info[200];
    int ni = 0;
    for (int i = crc_from; i < n; i++)
        if (i != 34 && i != 51 && i != 68) info[ni++] = b[i];
    uint16_t crc = v34_info_crc(info, 0, ni - 1);
    put_bits(b, &n, crc, 16);
    put_bits(b, &n, 0, 3);                          /* fill */
    m->tx_nbits = n;                                /* 88 */
    m->tx_bitpos = 0;
    m->tx_repeat = 0;
}

/* next 2D symbol in grid units (scaled later) */
static cf_t tx_symbol(v34_t *m)
{
    cf_t z = cf_make(0, 0);
    m->tx_count++;
    switch (m->tx_kind) {
    case TK_S:    return pt_rot(0, (m->tx_count & 1) ? 0 : 3);          /* 0 / 90 ccw */
    case TK_SBAR: return pt_rot(0, (m->tx_count & 1) ? 2 : 1);          /* 180 / 270 ccw */
    case TK_PP:   return pp_point((m->tx_count - 1) % 288);
    case TK_TRN: {
        int i1 = v34_scramble(&m->tx_scr, 1), i2 = v34_scramble(&m->tx_scr, 1);
        int I = 2 * i2 + i1, lab = 0;
        if (m->far16) { int q1 = v34_scramble(&m->tx_scr, 1), q2 = v34_scramble(&m->tx_scr, 1); lab = 2 * q2 + q1; }
        m->tx_z = I;                                /* the differential encoder starts from the last TRN symbol */
        return pt_rot(lab, I);
    }
    case TK_J: case TK_JD: case TK_MP: case TK_E: {
        int i1 = v34_scramble(&m->tx_scr, tx_next_bit(m)), i2 = v34_scramble(&m->tx_scr, tx_next_bit(m));
        int lab = 0;
        bool sixteen = m->far16 && m->tx_kind != TK_J && m->tx_kind != TK_JD;
        if (sixteen) { int q1 = v34_scramble(&m->tx_scr, tx_next_bit(m)), q2 = v34_scramble(&m->tx_scr, tx_next_bit(m)); lab = 2 * q2 + q1; }
        m->tx_z = (m->tx_z + 2 * i2 + i1) & 3;
        return pt_rot(lab, m->tx_z);
    }
    case TK_B1:
    case TK_DATA: {
        if (m->tx_count == 1 && m->tx_kind == TK_B1) m->tx_fpos = 8;
        if (m->tx_fpos >= 8) { v34_enc_frame(&m->enc, m->tx_frame); m->tx_fpos = 0; }
        cf_t p = m->tx_frame[m->tx_fpos++];
        return cf_scale(p, m->data_scale);
    }
    default:
        return z;
    }
}

static void state_tick(v34_t *m);

static float tx_sample(v34_t *m)
{
    const int su = geo_sym[m->s_tx];
    m->tx_u += geo_smp[m->s_tx];
    if (m->tx_u >= su) {
        m->tx_u -= su;
        state_tick(m);
        m->tx_head = (m->tx_head + 1) % V34_TX_SPAN;
        m->tx_sym[m->tx_head] = m->tx_qam ? tx_symbol(m) : cf_make(0, 0);
    }
    const float *pulse = tx_pulse[m->s_tx][m->hi_tx];
    float re = 0, im = 0;
    int k = m->tx_head;
    for (int j = 0; j < V34_TX_SPAN; j++) {
        float h = pulse[m->tx_u + su * j];
        re += m->tx_sym[k].re * h;
        im += m->tx_sym[k].im * h;
        k = (k == 0) ? V34_TX_SPAN - 1 : k - 1;
    }
    float y = (re * dsp_cos(m->tx_ph) - im * dsp_sin(m->tx_ph)) * m->tx_gain;
    m->tx_ph += m->tx_inc;
    return y;
}

/* ================================ QAM receiver ================================ */

static void rx_restart(v34_t *m, int mode)
{
    memset(m->eq, 0, sizeof m->eq);
    memset(m->eq_in, 0, sizeof m->eq_in);
    m->eq[V34_EQ_TAPS / 2] = cf_make(1, 0);
    m->theta = m->dtheta = m->timing_int = 0;
    m->symbols = 0;
    m->mse = AGC_TARGET;
    m->carrier = true;
    m->carrier_off = 0;
    m->ref_pow = m->mf_pow;
    m->agc_gain = sqrtf(AGC_TARGET / (m->mf_pow + 1e-3f));
    m->agc_fast = 480;
    m->tacq_n = 0;
    m->tacq = cf_make(0, 0);
    m->rx_mode = mode;
    m->rx_count = 0;
}

static int nearest4(cf_t z)                         /* rotation (cw quarters) of point 0 nearest to z */
{
    int b = 0;
    float be = 1e30f;
    for (int i = 0; i < 4; i++) { float e = cf_pow(cf_sub(z, pt_rot(0, i))); if (e < be) { be = e; b = i; } }
    return b;
}

static void rx_bit(v34_t *m, int bit);

static void mp_frame_done(v34_t *m, int nbits)
{
    const uint8_t *b = m->mp_bits;
    uint8_t info[200];
    int ni = 0;
    int last_info = nbits == 88 ? 68 : 170;         /* information ends before the CRC */
    for (int i = 18; i < last_info; i++) {
        bool start = (i == 34 || i == 51 || i == 68 || (nbits == 188 && (i == 85 || i == 102 || i == 119 || i == 136 || i == 153)));
        if (!start) info[ni++] = b[i];
    }
    uint16_t crc = 0;
    int cpos = nbits == 88 ? 69 : 171;
    for (int i = 0; i < 16; i++) crc |= (uint16_t)(b[cpos + i] << i);
    if (v34_info_crc(info, 0, ni - 1) != crc) { logf_(m, "MP with a bad CRC"); return; }
    int ca = 0, ac = 0, mask = 0;
    for (int i = 0; i < 4; i++) { ca |= b[20 + i] << i; ac |= b[24 + i] << i; }
    for (int i = 0; i < 14; i++) mask |= b[35 + i] << i;
    m->far_max_ca = ca * 2400;
    m->far_max_ac = ac * 2400;
    m->far_trellis = b[29] | (b[30] << 1);
    m->far_shaping = b[32];
    m->far_mask = mask;
    m->far_type = b[18];
    if (b[18]) {
        static const int pos[6] = { 52, 69, 86, 103, 120, 137 };
        for (int c = 0; c < 6; c++) {
            int v = 0;
            for (int i = 0; i < 16; i++) v |= b[pos[c] + i] << i;
            if (v & 0x8000) v -= 65536;
            m->far_h[c / 2][c & 1] = (float)v / 16384.0f;
        }
    }
    if (!m->far_mp) logf_(m, "MP received: max %d / %d bit/s, trellis %d, %s", m->far_max_ca, m->far_max_ac, m->far_trellis, b[18] ? "precoding" : "type 0");
    m->far_mp = true;
    if (b[33]) m->far_mp_ack = true;
}

/* descrambled bits of J / MP / E */
static void rx_bit(v34_t *m, int bit)
{
    m->rx_shift = (m->rx_shift << 1) | (uint32_t)(bit & 1);
    if (m->rx_mode == RX_J || m->rx_mode == RX_TRN) {
        uint16_t w = (uint16_t)m->rx_shift;
        m->rx_bitn++;
        /* J: the same 16-bit pattern twice in a row (once could be the descrambler settling) */
        if (w == 0x0991 || w == 0x0D91) {
            if (m->j_last == w && m->rx_bitn - m->j_at == 16) {
                if (!m->j_seen) logf_(m, "J received (%d-point)", w == 0x0D91 ? 16 : 4);
                m->j_seen = true;
                m->far16 = w == 0x0D91;
            }
            m->j_last = w;
            m->j_at = m->rx_bitn;
        }
        /* J' (sent once) after J */
        if (w == 0xF991 && m->j_last && m->rx_bitn - m->j_at == 16) { if (!m->jd_seen) logf_(m, "J' received"); m->jd_seen = true; }
    }
    if (m->rx_mode != RX_MP) return;
    /* MP: 17 ones, a 0, then the frame; E: 20 ones */
    if (m->mp_n == 0) {
        if (bit) { m->ones_run++; if (m->ones_run >= 20 && m->far_mp) { m->far_e = true; logf_(m, "E received"); } return; }
        if (m->ones_run >= 17) {                    /* start bit of a frame */
            for (int i = 0; i < 17; i++) m->mp_bits[i] = 1;
            m->mp_bits[17] = 0;
            m->mp_n = 18;
        }
        m->ones_run = 0;
        return;
    }
    m->mp_bits[m->mp_n++] = (uint8_t)bit;
    int len = (m->mp_n > 18 && m->mp_bits[18]) ? 188 : 88;
    if (m->mp_n >= len) { mp_frame_done(m, len); m->mp_n = 0; m->ones_run = 0; }
}

static float data_scale_for(const v34_params_t *p);
static void start_data_rx(v34_t *m);
static void choose_rate(v34_t *m);

static void rx_symbol(v34_t *m)
{
    cf_t z = cf_make(0, 0);
    for (int i = 0; i < V34_EQ_TAPS; i++) z = cf_add(z, cf_mul(m->eq[i], m->eq_in[i]));
    cf_t rot = cf_make(cosf(m->theta), sinf(m->theta));
    cf_t zr = cf_mulconj(z, rot);
    cf_t dec = cf_make(0, 0);
    bool adapt = true, track = true;
    m->rx_count++;

    switch (m->rx_mode) {
    case RX_S: {
        int r = nearest4(zr);
        dec = pt_rot(0, r);
        /* S -> S-bar: the point two symbols back differs by 180 degrees */
        /* both of the first two S-bar symbols turn by 180 degrees against S: a single noisy
         * symbol must not start PP early */
        if (m->rx_count > 24 && !m->sbar_seen) {
            cf_t c = cf_mulconj(zr, m->s_hist[1]);
            if (c.re < -0.5f * AGC_TARGET) {
                if (++m->sbar_run == 2) {
                    m->sbar_seen = true;
                    m->rx_count = 2;                /* this is S-bar symbol 2 */
                    logf_(m, "S -> S-bar seen");
                }
            } else m->sbar_run = 0;
        }
        m->s_hist[1] = m->s_hist[0];
        m->s_hist[0] = zr;
        if (m->sbar_seen && m->rx_count == 16) { m->rx_mode = m->state == V34_P4 || (m->state == V34_P3 && m->step == P3_J && !answerer(m)) ? RX_MP : RX_PP; m->rx_count = 0; }
        break;
    }
    case RX_PP: {
        /* the first PP_ALIGN symbols are only collected (no adaptation); then the offset of the
         * S-bar count (+-2 symbols) and the 90-degree ambiguity of the S-trained loops are
         * resolved together against the known PP sequence (period 48) */
        if (m->rx_count <= PP_ALIGN) {
            m->pp_buf[m->rx_count - 1] = zr;
            dec = zr;
            if (m->rx_count == PP_ALIGN) {
                float best = -1e30f;
                int bq = 0, bo = 0;
                for (int o = -2; o <= 2; o++)
                    for (int q = 0; q < 4; q++) {
                        cf_t qr = cf_make(cosf(q * DCM_PI / 2), sinf(q * DCM_PI / 2));
                        float sc = 0;
                        for (int i = 0; i < PP_ALIGN; i++) {
                            cf_t rr = cf_mulconj(m->pp_buf[i], qr);
                            cf_t ref = pp_point((i + o + 48) % 48);
                            sc += rr.re * ref.re + rr.im * ref.im;
                        }
                        if (sc > best) { best = sc; bq = q; bo = o; }
                    }
                m->theta += (float)bq * DCM_PI / 2;
                rot = cf_make(cosf(m->theta), sinf(m->theta));
                zr = cf_mulconj(z, rot);
                m->pp_off = bo;
                if (bo) logf_(m, "PP: S-bar count corrected by %d", bo);
            }
            break;
        }
        cf_t ref = pp_point((m->rx_count - 1 + m->pp_off + 48) % 48);
        dec = ref;
        if (m->rx_count + m->pp_off >= 288) { m->rx_mode = RX_TRN; m->rx_count = 0; m->rx_shift = 0; m->rx_trained = true; }
        break;
    }
    case RX_TRN: {
        int r = nearest4(zr);
        dec = pt_rot(0, r);
        /* TRN itself is not differential, but J after it is (from the last TRN symbol): decode
         * differentially all along so the J detector sees J's bits as soon as it starts */
        int I = (r - m->rx_z) & 3;
        rx_bit(m, v34_descramble(&m->rx_scr, I & 1));
        rx_bit(m, v34_descramble(&m->rx_scr, I >> 1));
        m->rx_z = r;
        if (m->rx_count > 256) m->train_mse += (m->mse - m->train_mse) * 0.01f;
        if (m->j_seen || m->jd_seen) m->rx_mode = (m->state == V34_P4 && m->jd_seen) ? RX_MP : RX_J;
        break;
    }
    case RX_J:
    case RX_MP: {
        int r = nearest4(zr), lab = 0;
        if (m->rx_mode == RX_MP && !m->far16 && false) lab = 0;
        dec = pt_rot(lab, r);
        int I = (r - m->rx_z) & 3;
        m->rx_z = r;
        rx_bit(m, v34_descramble(&m->rx_scr, I & 1));
        rx_bit(m, v34_descramble(&m->rx_scr, I >> 1));
        if (m->state == V34_P4 && m->rx_mode == RX_MP && m->tx_qam && m->mp_n == 0 && ++m->p4_cnt > 64) {
            m->p4_mse = m->p4_n++ ? m->p4_mse + (m->mse - m->p4_mse) * 0.01f : m->mse;
        }
        if (m->rx_mode == RX_J && m->jd_seen && m->state == V34_P4) { m->rx_mode = RX_MP; m->ones_run = 0; m->mp_n = 0; }
        if (m->far_e && m->rx_mode == RX_MP) {
            /* E ends on this symbol: B1 follows at the data rate */
            if (!m->rate) choose_rate(m);
            if (!m->rate) { fail(m, "no data rate both ends allow"); break; }
            start_data_rx(m);
            v34_dec_start_b1(&m->dec);
            m->rx_mode = RX_DATA;
            m->rx_count = 0;
        }
        break;
    }
    case RX_DATA: {
        float s = m->dec.p.rate ? data_scale_for(&m->dec.p) : 1.0f;
        cf_t g = cf_scale(zr, 1.0f / s), sl;
        v34_dec_point(&m->dec, g, &sl);
        dec = cf_scale(sl, s);
        break;
    }
    default:
        adapt = track = false;
        break;
    }

    cf_t err = cf_sub(dec, zr);
    if (adapt) m->mse += (cf_pow(err) - m->mse) * 0.02f;
    if (track) {
        cf_t pc = cf_mulconj(zr, dec);
        float pe = atan2f(pc.im, pc.re);
        bool acq = m->symbols < 100;
        float kp = acq ? 0.1f : 0.03f, ki = acq ? 0.002f : 0.0003f;
        m->dtheta += ki * pe;
        if (m->dtheta > 0.1f) m->dtheta = 0.1f;
        if (m->dtheta < -0.1f) m->dtheta = -0.1f;
        m->theta += kp * pe + m->dtheta;
        if (m->theta > DCM_PI) m->theta -= 2 * DCM_PI;
        if (m->theta < -DCM_PI) m->theta += 2 * DCM_PI;
    }
    if (adapt) {
        float xin = 0;
        for (int i = 0; i < V34_EQ_TAPS; i++) xin += cf_pow(m->eq_in[i]);
        float mu = (m->rx_mode == RX_PP ? 0.4f : m->rx_mode == RX_DATA ? v34_eq_mu_data : 0.1f) / (xin + 1e-3f);
        if (m->symbols < V34_EQ_TAPS / 2) mu = 0;
        cf_t e2 = cf_scale(cf_mul(err, rot), mu);
        for (int i = 0; i < V34_EQ_TAPS; i++) m->eq[i] = cf_add(m->eq[i], cf_mulconj(e2, m->eq_in[i]));
    }
    m->symbols++;
}

static void rx_half(v34_t *m, cf_t v)
{
    memmove(&m->eq_in[1], &m->eq_in[0], sizeof(cf_t) * (V34_EQ_TAPS - 1));
    m->eq_in[0] = v;
    m->half ^= 1;
    if (m->half) {
        if (m->rx_mode >= RX_S && m->tacq_n < 0) {
            cf_t dif = cf_sub(m->prev_sym, v);
            float e = dif.re * m->mid.re + dif.im * m->mid.im;
            const float lim = 4.0f * AGC_TARGET;
            if (e > lim) e = lim;
            if (e < -lim) e = -lim;
            bool acq = m->symbols < 100;
            float kp = acq ? 0.04f : 0.016f, ki = acq ? 0.0f : 8e-5f;
            m->timing_int += ki * e;
            if (m->timing_int > 0.003f) m->timing_int = 0.003f;
            if (m->timing_int < -0.003f) m->timing_int = -0.003f;
            m->tnext += kp * e + m->timing_int;
            rx_symbol(m);
        }
        m->prev_sym = v;
    } else {
        m->mid = v;
    }
}

static void rx_sample(v34_t *m, float x)
{
    m->mf_hist[m->mf_pos] = cf_make(x * dsp_cos(m->rx_ph), -x * dsp_sin(m->rx_ph));
    m->rx_ph += m->rx_inc;
    if (++m->mf_pos >= m->mf_taps) m->mf_pos = 0;
    cf_t y = cf_make(0, 0);
    int k = m->mf_pos;
    const float *mf = rx_mf[m->s_rx][m->hi_rx];
    for (int i = 0; i < m->mf_taps; i++) {
        y.re += mf[i] * m->mf_hist[k].re;
        y.im += mf[i] * m->mf_hist[k].im;
        if (++k >= m->mf_taps) k = 0;
    }
    float p = cf_pow(y);
    m->mf_pow += (p - m->mf_pow) * (1.0f / 64.0f);
    if (m->rx_mode == RX_WAIT_S) {
        /* S arrives: energy well above the floor for 10 ms. The first time the receiver starts
         * from scratch; later (phase 4) it keeps its equalizer and timing, which kept running */
        /* noise floor: follows the power down quickly and up slowly */
        /* the matched filter does not run in phase 2: for the first 16 ms its power is still
         * settling and the floor simply follows it */
        if (m->floor_warm < MS(16)) { m->floor_warm++; m->floor_pow = m->mf_pow + 1.0f; }
        else m->floor_pow += (m->mf_pow - m->floor_pow) * (m->mf_pow < m->floor_pow ? (1.0f / 64.0f) : (1.0f / 32768.0f));
        m->rx_count = (m->mf_pow > 2.0e4f && m->mf_pow > 30.0f * m->floor_pow) ? m->rx_count + 1 : 0;
        if (m->rx_count > 80) {
            if (!m->rx_trained) rx_restart(m, RX_S);
            else { m->rx_mode = RX_S; m->rx_count = 0; m->sbar_run = 0; m->pp_off = 0; m->carrier = true; m->carrier_off = 0; m->agc_fast = 0; m->ref_pow = m->mf_pow; }
            m->s_seen = true;
            logf_(m, "S detected (power %.0f, floor %.0f)", (double)m->mf_pow, (double)m->floor_pow);
        }
        if (!m->rx_trained) return;
    }
    if (m->rx_mode == RX_OFF) return;
    if (m->carrier && m->rx_mode != RX_WAIT_S) {     /* the gain stays as trained across silences */
        m->ref_pow += (m->mf_pow - m->ref_pow) * (m->agc_fast > 0 ? (1.0f / 64.0f) : (1.0f / 4096.0f));
        bool lost = m->mf_pow < 0.1f * m->ref_pow;
        m->carrier_off = lost ? m->carrier_off + 1 : 0;
        if (m->carrier_off > 400) m->carrier = false;
        float target = sqrtf(AGC_TARGET / (m->mf_pow + 1e-3f));
        if (m->agc_fast > 0) { m->agc_fast--; m->agc_gain += (target - m->agc_gain) * (1.0f / 32.0f); }
        else if (m->rx_mode < RX_DATA) m->agc_gain += (target - m->agc_gain) * (1.0f / 4096.0f);
    }
    y = cf_scale(y, m->agc_gain);
    if (m->tacq_n >= 0) {
        const float sps = m->rx_sps;
        uint32_t ph = (uint32_t)(int64_t)((float)m->tacq_n / sps * 4294967296.0f);
        float py = cf_pow(y);
        m->tacq.re += py * dsp_cos(ph);
        m->tacq.im -= py * dsp_sin(ph);
        if (++m->tacq_n >= 120) {
            float tau0 = -atan2f(m->tacq.im, m->tacq.re) * sps / (2.0f * DCM_PI);
            float newest = 119.0f;
            while (tau0 < newest) tau0 += sps;
            m->tnext = tau0 - newest;
            m->half = 0;
            m->tacq_n = -1;
        }
    }
    memmove(&m->yq[0], &m->yq[1], sizeof(cf_t) * (IP_TAPS - 1));
    m->yq[IP_TAPS - 1] = y;
    m->tnext -= 1.0f;
    while (m->tnext < -(float)(IP_TAPS / 2 - 1)) {
        float mu = m->tnext + (float)(IP_TAPS / 2);                   /* 0..1 after tap IP_TAPS/2 - 1 */
        const float *h = ip_tab[(int)(mu * IP_PHASES + 0.5f)];
        cf_t v = cf_make(0, 0);
        for (int i = 0; i < IP_TAPS; i++) { v.re += h[i] * m->yq[i].re; v.im += h[i] * m->yq[i].im; }
        m->tnext += m->rx_sps * 0.5f;
        rx_half(m, v);
    }
}

/* ================================ data mode ================================ */

static float data_scale_for(const v34_params_t *p)
{
    /* sqrt(2 / average power of the data constellation), from a quick run of the encoder */
    static v34_params_t last;
    static float last_s;
    if (last.rate == p->rate && last.s_idx == p->s_idx && last.M == p->M && last_s > 0) return last_s;
    v34_enc_t e;
    v34_enc_init(&e, p, true, NULL, NULL);
    double acc = 0;
    int n = 0;
    for (int f = 0; f < 200; f++) {
        cf_t pts[8];
        v34_enc_frame(&e, pts);
        for (int k = 0; k < 8; k++) { acc += cf_pow(pts[k]); n++; }
    }
    last = *p;
    last_s = sqrtf(2.0f / (float)(acc / n));
    return last_s;
}

static int data_get_bit(void *u)
{
    v34_t *m = u;
    if (m->tx_kind == TK_B1) return 1;
    return m->cfg.get_bit ? m->cfg.get_bit(m->cfg.user) : 1;
}

/* clause 11.4.1: the highest rate enabled in both modems that exceeds none of the four maxima
 * in the two MP sequences (symmetric mode) */
static void choose_rate(v34_t *m)
{
    int best = 0;
    for (int r = 2400; r <= max_rate_ours(m); r += 2400) {
        int bit = 1 << (r / 2400 - 1);
        if (!(m->far_mask & bit) || !rate_ok(m, r)) continue;
        if (r > m->far_max_ca || r > m->far_max_ac || r > m->my_ca || r > m->my_ac) continue;
        best = r;
    }
    m->rate = best;
}

static void start_data_tx(v34_t *m)
{
    v34_params_t p;
    v34_params(&p, m->s_tx, m->rate, m->far_shaping);
    v34_enc_init(&m->enc, &p, !answerer(m), data_get_bit, m);
    m->enc.trellis = m->far_trellis;
    memcpy(m->enc.h, m->far_h, sizeof m->enc.h);
    v34_enc_start_b1(&m->enc);
    m->data_scale = data_scale_for(&p);
    m->tx_kind = TK_B1;
    m->tx_count = 0;
}

static void start_data_rx(v34_t *m)
{
    v34_params_t p;
    v34_params(&p, m->s_rx, m->rate, false);
    v34_dec_init(&m->dec, &p, answerer(m), m->cfg.put_bit, m->cfg.user);
}

/* ================================ start-up state machine ================================ */

/* answerer: pick the symbol rate (the same both ways) that gives the best data rate, from our own
 * probe (call -> answer) and the caller's INFO1c (answer -> call); lower symbol rates win ties */
static void build_info1a(v34_t *m)
{
    int best = 0, best_r = -1;
    for (int sr = 0; sr < NSR; sr++) {
        int r_ca = m->cap[sr];
        int r_ac = m->info1c.rate[sr].max_rate * 2400;
        if (r_ac > m->cfg.max_rate) r_ac = m->cfg.max_rate / 2400 * 2400;
        int r = r_ca < r_ac ? r_ca : r_ac;
        if (r > best_r) { best_r = r; best = sr; }
    }
    memset(&m->info1a, 0, sizeof m->info1a);
    m->info1a.high_carrier = m->cap_hi[best];
    m->info1a.max_rate = m->cap[best] / 2400;
    m->info1a.rate_a_to_c = best;
    m->info1a.rate_c_to_a = best;
    m->info1a.freq_offset = -512;
    logf_(m, "symbol rate %.0f baud, up to %d bit/s", (double)v34_baud(best), best_r > 0 ? best_r : 0);
}

static void p3_begin(v34_t *m)
{
    set_state(m, V34_P3);
    /* symbol rates and carriers: the answerer chose the symbol rates (INFO1a); each receiver chose
     * the carrier of the direction it receives (INFO1c for answer -> call, INFO1a for call -> answer) */
    int s_ac = m->info1a.rate_a_to_c, s_ca = m->info1a.rate_c_to_a;
    if (s_ac < 0 || s_ac >= NSR) s_ac = 0;
    if (s_ca < 0 || s_ca >= NSR) s_ca = 0;
    if (answerer(m)) {
        m->s_tx = s_ac; m->s_rx = s_ca;
        m->hi_tx = m->info1c.rate[s_ac].high_carrier;
        m->hi_rx = m->info1a.high_carrier;
    } else {
        m->s_tx = s_ca; m->s_rx = s_ac;
        m->hi_tx = m->info1a.high_carrier;
        m->hi_rx = m->info1c.rate[s_ac].high_carrier;
    }
    m->tx_inc = (uint32_t)(int64_t)(v34_carrier(m->s_tx, m->hi_tx) / FS * 4294967296.0f);
    m->rx_inc = (uint32_t)(int64_t)(v34_carrier(m->s_rx, m->hi_rx) / FS * 4294967296.0f);
    m->tx_gain = m->amp / tx_cal[m->s_tx][m->hi_tx];
    m->tx_u = 0;
    m->rx_sps = (float)FS / v34_baud(m->s_rx);
    m->mf_taps = mf_taps_of[m->s_rx];
    memset(m->mf_hist, 0, sizeof m->mf_hist);
    m->mf_pos = 0;
    logf_(m, "phase 3: %.0f baud out at %.0f Hz, %.0f baud in at %.0f Hz", (double)v34_baud(m->s_tx), (double)v34_carrier(m->s_tx, m->hi_tx),
          (double)v34_baud(m->s_rx), (double)v34_carrier(m->s_rx, m->hi_rx));
    v34_scr_init(&m->tx_scr, !answerer(m));
    v34_scr_init(&m->rx_scr, answerer(m));
    m->tx_kind = TK_SIL;
    m->tx_qam = true;
    m->rx_mode = answerer(m) ? RX_OFF : RX_WAIT_S;
    m->rx_count = 0;
    m->floor_pow = m->mf_pow + 1.0f;
    m->floor_warm = 0;
    m->s_seen = m->sbar_seen = m->j_seen = m->jd_seen = false;
    step(m, P3_SIL);
}

/* lengths in symbols at 2400 baud, scaled to our symbol rate so they last as long in time */
static int scaled(const v34_t *m, int syms2400) { return (int)((long)syms2400 * (long)v34_baud(m->s_tx) / 2400); }

static void ec_control(v34_t *m)
{
    /* our own phase 3 training, alone on the line */
    if (m->cfg.echo_bulk == -2) return;
    if (m->state == V34_P3 && m->step == P3_TX) {
        bool measure = m->cfg.echo_bulk < 0;
        if (m->tx_kind == TK_S && m->tx_count == 1) ec_set_mu(&m->ec, measure ? 0.0f : 0.5f);
        else if (m->tx_kind == TK_TRN && m->tx_count == 2 && measure) ec_delay_start(&m->ec);
        else if (m->tx_kind == TK_TRN && m->tx_count == scaled(m, 400) && measure) { int dl = ec_delay_finish(&m->ec); ec_set_mu(&m->ec, 0.5f); logf_(m, "echo delay %d", dl + 8); }
        else if (m->tx_kind == TK_TRN && m->tx_count == scaled(m, 1300)) ec_set_mu(&m->ec, 0.2f);
        else if (m->tx_kind == TK_TRN && m->tx_count == scaled(m, 1900)) ec_set_mu(&m->ec, 0.05f);
    } else if (m->state == V34_P3 && m->step == P3_J && m->ec.mu > 0) {
        ec_set_mu(&m->ec, 0.0f);
        m->ec_trained = true;
        logf_(m, "echo canceller trained: %.1f dB", (double)ec_erle_db(&m->ec));
    } else if (m->state == V34_DATA && m->ec_trained) {
        ec_set_mu(&m->ec, v34_ec_mu_data);
    }
}

#define TRN3_SYMS(m) scaled(m, 2400)                 /* our phase 3 TRN: 1 s */
#define TRN4_SYMS(m) scaled(m, 1200)                 /* phase 4 TRN: 500 ms */

/* called once per transmitted symbol (phase 3 on) */
static void state_tick(v34_t *m)
{
    if (!m->tx_qam) return;
    ec_control(m);
    switch (m->step) {
    case P3_SIL:
        if (answerer(m) && m->t >= MS(70)) { step(m, P3_TX); m->tx_kind = TK_S; m->tx_count = 0; }
        break;
    case P3_TX:
        if (m->tx_kind == TK_S && m->tx_count >= 128) { m->tx_kind = TK_SBAR; m->tx_count = 0; }
        else if (m->tx_kind == TK_SBAR && m->tx_count >= 16) { m->tx_kind = TK_PP; m->tx_count = 0; }
        else if (m->tx_kind == TK_PP && m->tx_count >= 288) { m->tx_kind = TK_TRN; m->tx_count = 0; m->tx_scr.reg = 0; }
        else if (m->tx_kind == TK_TRN && m->tx_count >= TRN3_SYMS(m)) {
            m->tx_kind = TK_J; m->tx_count = 0;
            load_bits(m, j_pat[0], 1);               /* we ask for the 4-point constellation */
            step(m, P3_J);
            if (!answerer(m)) logf_(m, "phase 3: J sent, waiting for S");
        }
        break;
    case P3_J:
        if (answerer(m)) {
            /* until the caller's S -> S-bar, then silence while it trains us */
            if (m->sbar_seen) { m->tx_kind = TK_SIL; step(m, P3_RX); }
        } else if (m->s_seen && m->sbar_seen && (m->tx_bitpos % 16) == 0) {
            /* phase 4 (caller): finish the J being sent, then J' once, then TRN */
            set_state(m, V34_P4);
            m->tx_kind = TK_JD; m->tx_count = 0;
            load_bits(m, jd_pat, 0);
            step(m, P4_TX);
            m->rx_mode = RX_MP;                      /* the answerer's TRN, then its MP */
            m->rx_count = 0;
            m->ones_run = 0;
            m->mp_n = 0;
            logf_(m, "phase 4: J' then TRN");
        }
        break;
    case P3_RX:
        /* answerer: the caller's PP/TRN/J; on J, phase 4 starts with S */
        if (m->j_seen && m->t >= MS(20)) {
            set_state(m, V34_P4);
            m->tx_kind = TK_S; m->tx_count = 0;
            step(m, P4_TX);
            m->j_seen = false;
            m->rx_mode = RX_J;                       /* the caller keeps sending J until it sees our S-bar, then J' */
            logf_(m, "phase 4: S S-bar TRN");
        }
        break;
    case P3_WAIT:
        /* caller: J from the answerer received, wait a little, then our own training */
        if (m->t >= MS(100)) { step(m, P3_TX); m->tx_kind = TK_S; m->tx_count = 0; m->rx_mode = RX_OFF; m->s_seen = m->sbar_seen = false; }
        break;
    case P4_TX:
        if (m->tx_kind == TK_S && m->tx_count >= 128) { m->tx_kind = TK_SBAR; m->tx_count = 0; }
        else if (m->tx_kind == TK_SBAR && m->tx_count >= 16) { m->tx_kind = TK_TRN; m->tx_count = 0; m->tx_scr.reg = 0; }
        else if (m->tx_kind == TK_JD && m->tx_bitpos >= m->tx_nbits) { m->tx_kind = TK_TRN; m->tx_count = 0; m->tx_scr.reg = 0; }
        else if (m->tx_kind == TK_TRN && m->tx_count >= TRN4_SYMS(m) && m->rx_mode == RX_MP) {
            m->mp_acked_tx = m->far_mp;
            build_mp(m);
            m->tx_kind = TK_MP; m->tx_count = 0; m->mp_sent = 0;
            step(m, P4_MP);
        }
        break;
    case P4_MP:
        if (m->tx_bitpos >= m->tx_nbits) {           /* a whole MP sent */
            if (m->mp_acked_tx) m->mp_sent++;
            if (m->mp_sent >= 1 && (m->far_mp_ack || m->far_e)) {
                if (!m->rate) choose_rate(m);
                if (!m->rate) { fail(m, "no data rate both ends allow"); break; }
                load_bits(m, "11111111111111111111", 0);   /* E: 20 ones */
                m->tx_kind = TK_E;
                step(m, P4_E);
                logf_(m, "E sent, %d bit/s", m->rate);
            } else {
                m->mp_acked_tx = m->far_mp;
                build_mp(m);
            }
        }
        if (m->t > MS(6000)) fail(m, "no MP from the far end");
        break;
    case P4_E:
        if (m->tx_bitpos >= m->tx_nbits) {
            start_data_tx(m);
            step(m, P4_B1);
        }
        break;
    case P4_B1:
        if (m->enc.frames >= (uint32_t)m->enc.p.P) {
            m->tx_kind = TK_DATA;
            step(m, D_RUN);
            if (m->rx_mode == RX_DATA) set_state(m, V34_DATA);
        }
        break;
    case D_RUN:
        if (m->state != V34_DATA && m->rx_mode == RX_DATA && m->dec.frames >= (uint32_t)m->dec.p.P + 2) set_state(m, V34_DATA);
        if (m->state == V34_DATA && m->t % MS(5000) == 0 && m->t > 0) {
            logf_(m, "data: MSE %.1f dB below point 0, %u of %u frames bad",
                  (double)(10.0f * log10f(AGC_TARGET / (m->dec.mse + 1e-9f))),
                  (unsigned)m->dec.bad_frames, (unsigned)m->dec.frames);
        }
        break;
    default:
        break;
    }
}

/* phase 2, per sample */
static void p2_tick(v34_t *m, float rx)
{
    dpsk_rx_sample(&m->irx, rx);
    tone_detect(m, rx);
    bool lpd = false;
    if (m->step == A2_L2 || m->step == C2_L2) lpd = lp_tone_detect(m, rx);
    if ((m->step == A2_RXL || m->step == C2_RXL) && m->t >= MS(50 + 160 + 40)) lp_analyse_sample(m, rx);
    long t = m->t;
    switch (m->step) {
    /* ---------------- answer ---------------- */
    case A2_SIL:
        if (t >= MS(m->cfg.p1_silence_ms)) { send_info(m, 0); step(m, A2_INFO0); }
        break;
    case A2_INFO0:
        if (m->ipos >= m->inbits && t > MS(10)) { send_tone(m); step(m, A2_TONE); }
        break;
    case A2_TONE:
        if (t >= MS(50) && m->info0_ok && m->tone_on) {
            m->tone_sign = -1.0f;                    /* first reversal of A */
            m->my_rev_at = m->elapsed;
            m->rev_count = 0;
            m->reversal = false;
            step(m, A2_REV1);
            logf_(m, "tone B and INFO0c: reversing A");
        } else if (t >= MS(600) && !m->info0_ok) { send_info(m, 0); step(m, A2_INFO0); }
        break;
    case A2_REV1:
        if (m->rev_count >= 1) {
            m->rtd_ms = (int)((m->rev_at[0] - m->my_rev_at) * 1000 / FS) - 40;
            if (m->rtd_ms < 0) m->rtd_ms = 0;
            logf_(m, "B reversal: round trip %d ms", m->rtd_ms);
            step(m, A2_REV1_DONE);
        } else if (t > MS(2000)) { m->tone_sign = 1.0f; step(m, A2_TONE); }
        break;
    case A2_REV1_DONE:
        if (m->elapsed - m->rev_at[0] >= MS(40)) { m->tone_sign = 1.0f; step(m, A2_REV2); }
        break;
    case A2_REV2:
        if (t >= MS(10)) { m->tx_kind = TK_LP; m->lp_n = 0; m->lp_det_hits = 0; m->lp_det_n = 0; step(m, A2_L1); }
        break;
    case A2_L1:
        if (m->lp_n >= MS(160)) step(m, A2_L2);
        break;
    case A2_L2:
        if ((lpd && t > MS(40)) || t > MS(550) + MS(m->rtd_ms)) {
            send_tone(m);
            step(m, A2_TONE2);
            logf_(m, "L1/L2 sent; tone B %s", lpd ? "heard" : "not heard (timeout)");
        }
        break;
    case A2_TONE2:
        if (t >= MS(50)) { m->tone_sign = -1.0f; step(m, A2_TONE2_REV); }
        break;
    case A2_TONE2_REV:
        if (t >= MS(10)) { m->tx_kind = TK_SIL; m->rev_count = 0; step(m, A2_SIL2); }
        break;
    case A2_SIL2:
        if (m->rev_count >= 1) {
            memset(m->lp_acc, 0, sizeof m->lp_acc);
            memset(m->lp_pow, 0, sizeof m->lp_pow);
            memset(m->lp_var, 0, sizeof m->lp_var);
            m->lp_windows = 0;
            m->lpa_n = 0;
            step(m, A2_RXL);
        } else if (t > MS(2000)) fail(m, "no tone B reversal before the caller's L1");
        break;
    case A2_RXL:
        /* 50 ms for the reversal tail and the start of L1, then L1 (160 ms) and 400 ms of L2 */
        if (t >= MS(50 + 160 + 400)) {
            m->lp_snr_db = lp_band_snr(m, 0, true);
            probe_caps(m);
            log_caps(m);
            v34_info_rx_init(&m->inf, V34_INFO1C);
            m->info1_ok = false;
            send_tone(m);
            step(m, A2_TONE3);
        }
        break;
    case A2_TONE3:
        if (m->info1_ok) { build_info1a(m); send_info(m, 2); step(m, A2_INFO1); }
        else if (t > MS(3000)) fail(m, "no INFO1c");
        break;
    case A2_INFO1:
        if (m->ipos >= m->inbits) { m->tx_kind = TK_SIL; p3_begin(m); }
        break;

    /* ---------------- call ---------------- */
    case C2_SIL:
        if (t >= MS(m->cfg.p1_silence_ms)) { send_info(m, 0); step(m, C2_INFO0); }
        break;
    case C2_INFO0:
        if (m->ipos >= m->inbits && t > MS(10)) { send_tone(m); m->rev_count = 0; step(m, C2_TONE); }
        break;
    case C2_TONE:
        if (m->info0_ok && m->rev_count >= 1) { step(m, C2_TONE_REV_WAIT); }
        else if (t > MS(600) && !m->info0_ok) { send_info(m, 0); step(m, C2_INFO0); }
        break;
    case C2_TONE_REV_WAIT:
        if (m->elapsed - m->rev_at[0] >= MS(40)) { m->tone_sign = -1.0f; m->my_rev_at = m->elapsed; step(m, C2_TONE_REV); }
        break;
    case C2_TONE_REV:
        if (t >= MS(10)) { m->tx_kind = TK_SIL; step(m, C2_SIL2); }
        break;
    case C2_SIL2:
        if (m->rev_count >= 2) {
            m->rtd_ms = (int)((m->rev_at[1] - m->my_rev_at) * 1000 / FS) - 40;
            if (m->rtd_ms < 0) m->rtd_ms = 0;
            logf_(m, "second A reversal: round trip %d ms", m->rtd_ms);
            memset(m->lp_acc, 0, sizeof m->lp_acc);
            memset(m->lp_pow, 0, sizeof m->lp_pow);
            memset(m->lp_var, 0, sizeof m->lp_var);
            m->lp_windows = 0;
            m->lpa_n = 0;
            step(m, C2_RXL);
        } else if (t > MS(2000)) fail(m, "no second tone A reversal");
        break;
    case C2_RXL:
        if (t >= MS(50 + 160 + 300)) {
            m->lp_snr_db = lp_band_snr(m, 0, true);
            probe_caps(m);
            log_caps(m);
            memset(&m->info1c, 0, sizeof m->info1c);
            for (int sr = 0; sr < NSR; sr++) {
                m->info1c.rate[sr].high_carrier = m->cap_hi[sr];
                m->info1c.rate[sr].max_rate = m->cap[sr] / 2400;
            }
            m->info1c.freq_offset = -512;
            send_tone(m);
            m->rev_count = 0;
            step(m, C2_TONE2);
        }
        break;
    case C2_TONE2:
        if (m->rev_count >= 1) step(m, C2_TONE2_REV_WAIT);
        else if (t > MS(900) + MS(m->rtd_ms)) { m->rev_at[0] = m->elapsed - MS(40); step(m, C2_TONE2_REV_WAIT); }
        break;
    case C2_TONE2_REV_WAIT:
        if (m->elapsed - m->rev_at[m->rev_count >= 1 ? 0 : 0] >= MS(40)) { m->tone_sign = -1.0f; step(m, C2_TONE2_REV); }
        break;
    case C2_TONE2_REV:
        if (t >= MS(10)) { m->tx_kind = TK_LP; m->lp_n = 0; m->lp_det_hits = 0; m->lp_det_n = 0; step(m, C2_L1); }
        break;
    case C2_L1:
        if (m->lp_n >= MS(160)) step(m, C2_L2);
        break;
    case C2_L2:
        if ((lpd && t > MS(40)) || t > MS(550) + MS(m->rtd_ms)) {
            send_info(m, 1);
            step(m, C2_INFO1);
            logf_(m, "L1/L2 sent, INFO1c");
        }
        break;
    case C2_INFO1:
        if (m->ipos >= m->inbits) {
            m->tx_kind = TK_SIL;
            v34_info_rx_init(&m->inf, V34_INFO1A);
            m->info1_ok = false;
            step(m, C2_SIL3);
        }
        break;
    case C2_SIL3:
        if (m->info1_ok) p3_begin(m);
        else if (t > MS(1500) + MS(m->rtd_ms)) fail(m, "no INFO1a");
        break;
    default:
        break;
    }
}

/* ================================ public ================================ */

void v34_init(v34_t *m, const v34_config_t *cfg)
{
    build_tables();
    memset(m, 0, sizeof *m);
    m->cfg = *cfg;
    if (m->cfg.min_rate <= 0) m->cfg.min_rate = 2400;
    if (m->cfg.max_rate <= 0) m->cfg.max_rate = 33600;
    float amp = powf(10.0f, m->cfg.tx_dbfs / 20.0f) * 32767.0f;
    m->amp = amp;
    m->tx_gain = amp / tx_cal[0][1];                  /* from phase 3 on: amp / tx_cal[symbol rate][carrier] */
    m->tone_gain = amp * powf(10.0f, -1.0f / 20.0f) * 1.41421356f;     /* tone A/B: 1 dB below nominal */
    m->guard_gain = amp * powf(10.0f, -7.0f / 20.0f) * 1.41421356f;    /* answerer's 1800 Hz guard tone */
    /* L2 at nominal power; L1 is 6 dB above (clipped by the int16 range if the nominal is high) */
    m->lp_gain = amp / lp_rms;
    m->tone_inc = (uint32_t)(int64_t)((cfg->role == V34_ANSWER ? 2400.0f : 1200.0f) / FS * 4294967296.0f);
    m->guard_inc = (uint32_t)(int64_t)(1800.0f / FS * 4294967296.0f);
    ec_init(&m->ec, m->cfg.echo_bulk >= 0 ? m->cfg.echo_bulk : 0);
    ec_set_mu(&m->ec, 0);
}

void v34_start(v34_t *m)
{
    v34_config_t c = m->cfg;
    float am = m->amp, g = m->tx_gain, tg = m->tone_gain, gg = m->guard_gain, lg = m->lp_gain;
    uint32_t ti = m->tone_inc, gi = m->guard_inc;
    int16_t *tap = m->clean_tap;
    memset(m, 0, sizeof *m);
    m->cfg = c;
    m->amp = am; m->tx_gain = g; m->tone_gain = tg; m->guard_gain = gg; m->lp_gain = lg; m->tone_inc = ti; m->guard_inc = gi;
    m->clean_tap = tap;
    ec_init(&m->ec, c.echo_bulk >= 0 ? c.echo_bulk : 0);
    ec_set_mu(&m->ec, 0);
    dpsk_rx_init(&m->irx, answerer(m) ? 1200.0f : 2400.0f, info_put_bit, m);
    v34_info_rx_init(&m->inf, V34_INFO0);
    m->tone_sign = 1.0f;
    set_state(m, V34_P2);
    step(m, answerer(m) ? A2_SIL : C2_SIL);
    logf_(m, "V.34 phase 2 (%s)", answerer(m) ? "answer" : "call");
}

void v34_stop(v34_t *m) { m->state = V34_IDLE; m->tx_qam = false; m->tx_kind = TK_SIL; }

void v34_process(v34_t *m, const int16_t *rx, int16_t *tx, int n)
{
    for (int i = 0; i < n; i++) {
        if (m->state == V34_IDLE || m->state == V34_FAILED) { tx[i] = 0; continue; }
        float x = (float)rx[i];
        float y;
        if (m->tx_qam) y = tx_sample(m);
        else y = p2_sample(m);
        tx[i] = dsp_sat16(y);
        if (m->state == V34_P2) p2_tick(m, x);
        else {
            float c = (m->cfg.echo_bulk == -2) ? x : ec_process(&m->ec, (float)tx[i], x);
            if (m->clean_tap && i < 64) m->clean_tap[i] = dsp_sat16(c);
            rx_sample(m, c);
            /* events that depend on the receiver but not on a symbol tick */
            if (m->state == V34_P3 && !answerer(m) && m->step == P3_SIL && m->j_seen) {
                step(m, P3_WAIT);
                m->j_seen = false;
            }
            if (m->state == V34_P3 && m->step == P3_J && m->rx_mode == RX_OFF && m->tx_kind == TK_J) {
                m->rx_mode = RX_WAIT_S;
                m->rx_count = 0;
                m->floor_pow = m->mf_pow + 1.0f;
                m->s_seen = m->sbar_seen = false;
                m->j_last = 0;
            }
        }
        m->t++;
        m->elapsed++;
        if (m->state >= V34_P2 && m->state < V34_DATA && m->elapsed > MS(30000)) fail(m, "start-up took too long");
    }
}
