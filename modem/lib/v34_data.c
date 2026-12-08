#include "v34_data.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>

/* Y0 timing (SPEC-CHECK): Y0 for 4D symbol m is bit t1 of the encoder state at m, i.e. it depends
 * on the inputs up to m-1 ("an inherent delay of one 4D symbol", 9.6.3.2). spandsp uses the bit
 * one symbol later; build with -DV34_Y0_SPANDSP to try that reading if a real modem's data
 * comes out wrong while training works. */

static const int J_tab[V34_NRATES] = { 7, 8, 7, 7, 7, 8 };
static const int P_tab[V34_NRATES] = { 12, 12, 14, 15, 16, 15 };
static const int rate_max[V34_NRATES] = { 21600, 26400, 26400, 28800, 31200, 33600 };
static const int baud_a[V34_NRATES] = { 1, 8, 7, 5, 4, 10 }, baud_c[V34_NRATES] = { 1, 7, 6, 4, 3, 7 };
static const int car_lo[V34_NRATES][2] = { { 2, 3 }, { 3, 5 }, { 3, 5 }, { 3, 5 }, { 4, 7 }, { 4, 7 } };
static const int car_hi[V34_NRATES][2] = { { 3, 4 }, { 2, 3 }, { 2, 3 }, { 2, 3 }, { 3, 5 }, { 4, 7 } };
/* Table 12 (superframe sync), leftmost first */
static const char *const v0_pat[2] = { "01110111111110", "0111011111111010" };

/* Table 13: Y4..Y1 from the 2D subset labels s(2m), s(2m+1) (spandsp's reading; SPEC-CHECK) */
static const uint8_t cei[8][8] = {
    { 0, 0, 1, 1, 8, 8, 9, 9 },     { 3, 2, 2, 3, 11, 10, 10, 11 }, { 5, 5, 4, 4, 13, 13, 12, 12 },
    { 6, 7, 7, 6, 14, 15, 15, 14 }, { 8, 8, 9, 9, 0, 0, 1, 1 },     { 11, 10, 10, 11, 3, 2, 2, 3 },
    { 13, 13, 12, 12, 5, 5, 4, 4 }, { 14, 15, 15, 14, 6, 7, 7, 6 }
};

float v34_baud(int s) { return 2400.0f * (float)baud_a[s] / (float)baud_c[s]; }
float v34_carrier(int s, bool high)
{
    const int *f = high ? car_hi[s] : car_lo[s];
    return v34_baud(s) * (float)f[0] / (float)f[1];
}
int v34_symbol_rate_min(int s) { return s == 0 ? 2400 : 4800; }
int v34_symbol_rate_max(int s) { return rate_max[s]; }

bool v34_params(v34_params_t *p, int s, int rate, bool expanded)
{
    memset(p, 0, sizeof *p);
    if (s < 0 || s >= V34_NRATES || rate % 2400 || rate < v34_symbol_rate_min(s) || rate > rate_max[s]) return false;
    p->s_idx = s;
    p->rate = rate;
    p->J = J_tab[s];
    p->P = P_tab[s];
    p->N = rate * 28 / (100 * p->J);
    p->b = (p->N + p->P - 1) / p->P;
    p->r = p->N - (p->b - 1) * p->P;
    if (p->b > 12) {
        p->K = p->b - 12;
        while (p->K >= 32) { p->q++; p->K -= 8; }
    }
    /* minimum M: smallest with M^8 >= 2^K; expanded: nearest to 1.25 * 2^(K/8), at least the minimum */
    int m = 1;
    while (pow((double)m, 8.0) < pow(2.0, (double)p->K)) m++;
    int me = (int)floor(1.25 * pow(2.0, p->K / 8.0) + 0.5);
    if (me < m) me = m;
    p->expanded = expanded;
    p->M = expanded ? me : m;
    p->L = 4 * p->M * (1 << p->q);
    return p->L <= 1664;
}

/* ---------------- superconstellation (clause 9.5) ---------------- */
int8_t v34_qsc[416][2];
static int16_t qsc_inv[23][23];          /* (x - 1) / 4 + 11, (y - 1) / 4 + 11 -> label, -1 = none */
static bool tables_ready;

static int qsc_cmp(const void *a, const void *b)
{
    const int8_t *p = a, *q = b;
    int ma = p[0] * p[0] + p[1] * p[1], mb = q[0] * q[0] + q[1] * q[1];
    if (ma != mb) return ma - mb;
    return q[1] - p[1];                   /* equal magnitude: larger imaginary part first */
}

void v34_tables_init(void)
{
    if (tables_ready) return;
    static int8_t all[23 * 23][2];
    int n = 0;
    for (int y = -11; y <= 11; y++)
        for (int x = -11; x <= 11; x++) { all[n][0] = (int8_t)(4 * x + 1); all[n][1] = (int8_t)(4 * y + 1); n++; }
    qsort(all, (size_t)n, 2, qsc_cmp);
    memcpy(v34_qsc, all, sizeof v34_qsc);
    for (int i = 0; i < 23; i++) for (int j = 0; j < 23; j++) qsc_inv[i][j] = -1;
    for (int i = 0; i < 416; i++) qsc_inv[(v34_qsc[i][0] - 1) / 4 + 11][(v34_qsc[i][1] - 1) / 4 + 11] = (int16_t)i;
    tables_ready = true;
}

/* ---------------- scrambler ---------------- */
void v34_scr_init(v34_scr_t *s, bool call_tx) { s->reg = 0; s->tap = call_tx ? 17 : 4; }
int v34_scramble(v34_scr_t *s, int in)
{
    int out = (in ^ (int)(s->reg >> s->tap) ^ (int)(s->reg >> 22)) & 1;
    s->reg = (s->reg << 1) | (uint32_t)out;
    return out;
}
int v34_descramble(v34_scr_t *s, int in)
{
    int out = (in ^ (int)(s->reg >> s->tap) ^ (int)(s->reg >> 22)) & 1;
    s->reg = (s->reg << 1) | (uint32_t)(in & 1);
    return out;
}

/* ---------------- shared pieces ---------------- */
static int subset_label(int x, int y)
{
    int xo = x ^ y, xx = xo & 2;
    return ((xo & 4) ^ (xx << 1)) | (x & 2) | (xx >> 1);
}

static void rot_cw(int *x, int *y, int q)
{
    for (int i = 0; i < (q & 3); i++) { int t = *x; *x = *y; *y = -t; }
}

static int next16(int st, int y)
{
    int t1 = st & 1, t2 = (st >> 1) & 1, t3 = (st >> 2) & 1, t4 = (st >> 3) & 1;
    int y1 = y & 1, y2 = (y >> 1) & 1;
    return (t2 ^ y1) | ((t3 ^ y2) << 1) | ((t4 ^ t1 ^ y2) << 2) | (t1 << 3);
}
static int next32(int st, int y)
{
    int t[6], y_[5];
    for (int i = 1; i <= 5; i++) t[i] = (st >> (i - 1)) & 1;
    for (int i = 1; i <= 4; i++) y_[i] = (y >> (i - 1)) & 1;
    int n1 = t[2] ^ y_[2], n2 = t[3] ^ y_[4], n3 = t[4] ^ y_[1], n4 = t[5] ^ y_[2], n5 = t[1];
    return n1 | (n2 << 1) | (n3 << 2) | (n4 << 3) | (n5 << 4);
}
static int next64(int st, int y)
{
    int t[7], y_[5];
    for (int i = 1; i <= 6; i++) t[i] = (st >> (i - 1)) & 1;
    for (int i = 1; i <= 4; i++) y_[i] = (y >> (i - 1)) & 1;
    int n6 = t[6] ^ t[5] ^ ((t[5] ^ y_[1]) & t[4]) ^ y_[4];
    int n5 = t[6] ^ t[5] ^ t[3] ^ y_[3] ^ (y_[2] & t[4]);
    int n4 = t[4] ^ t[5] ^ y_[1];
    int n3 = t[4], n2 = t[1], n1 = t[2] ^ t[4] ^ y_[2];
    return n1 | (n2 << 1) | (n3 << 2) | (n4 << 3) | (n5 << 4) | (n6 << 5);
}

static int v0_bit(const v34_params_t *p, int idx)
{
    const char *s = v0_pat[p->J == 8];
    return (idx < (int)strlen(s)) ? s[idx] - '0' : 0;
}

/* shell mapping tables for the current M */
/* g2, g4, g8, z8 of clause 9.4 (zero outside their ranges); 64-bit: z8 reaches M^8 */
typedef struct { uint64_t g2[160], g4[160], g8[160], z8[161]; int M; } shell_t;

static void shell_build(shell_t *s, int M)
{
    memset(s, 0, sizeof *s);
    s->M = M;
    for (int p = 0; p <= 2 * (M - 1); p++) s->g2[p] = (uint64_t)(M - abs(p - M + 1));
    for (int p = 0; p <= 4 * (M - 1); p++) { uint64_t a = 0; for (int i = 0; i <= p; i++) a += s->g2[i] * s->g2[p - i]; s->g4[p] = a; }
    for (int p = 0; p <= 8 * (M - 1); p++) { uint64_t a = 0; for (int i = 0; i <= p; i++) a += s->g4[i] * s->g4[p - i]; s->g8[p] = a; }
    uint64_t acc = 0;
    for (int p = 0; p <= 8 * (M - 1) + 1; p++) { s->z8[p] = acc; if (p <= 8 * (M - 1)) acc += s->g8[p]; }
}

static void shell_map(const shell_t *s, uint32_t r0, int m[8])
{
    int M = s->M;
    if (M <= 1) { for (int i = 0; i < 8; i++) m[i] = 0; return; }
    int A = 0;
    while (A + 1 <= 8 * (M - 1) && s->z8[A + 1] <= r0) A++;
    int64_t r1 = (int64_t)r0 - (int64_t)s->z8[A];
    int B = 0;
    while ((int64_t)s->g4[B] * (int64_t)s->g4[A - B] <= r1) { r1 -= (int64_t)s->g4[B] * (int64_t)s->g4[A - B]; B++; }
    int64_t r2 = r1 % (int64_t)s->g4[B], r3 = (r1 - r2) / (int64_t)s->g4[B];
    int C = 0;
    while ((int64_t)s->g2[C] * (int64_t)s->g2[B - C] <= r2) { r2 -= (int64_t)s->g2[C] * (int64_t)s->g2[B - C]; C++; }
    int D = 0;
    while ((int64_t)s->g2[D] * (int64_t)s->g2[A - B - D] <= r3) { r3 -= (int64_t)s->g2[D] * (int64_t)s->g2[A - B - D]; D++; }
    int E = (int)(r2 % (int64_t)s->g2[C]), F = (int)((r2 - E) / (int64_t)s->g2[C]);
    int G = (int)(r3 % (int64_t)s->g2[D]), H = (int)((r3 - G) / (int64_t)s->g2[D]);
    if (C < M) { m[0] = E; m[1] = C - E; } else { m[1] = M - 1 - E; m[0] = C - m[1]; }
    if (B - C < M) { m[2] = F; m[3] = B - C - F; } else { m[3] = M - 1 - F; m[2] = B - C - m[3]; }
    if (D < M) { m[4] = G; m[5] = D - G; } else { m[5] = M - 1 - G; m[4] = D - m[5]; }
    if (A - B - D < M) { m[6] = H; m[7] = A - B - D - H; } else { m[7] = M - 1 - H; m[6] = A - B - D - m[7]; }
}

static bool shell_unmap(const shell_t *s, const int m[8], uint32_t *out)
{
    int M = s->M;
    if (M <= 1) { *out = 0; return true; }
    for (int i = 0; i < 8; i++) if (m[i] < 0 || m[i] >= M) return false;
    int C = m[0] + m[1], BC = m[2] + m[3], D = m[4] + m[5], ABD = m[6] + m[7];
    int B = C + BC, A = B + D + ABD;
    int E = C < M ? m[0] : M - 1 - m[1];
    int F = BC < M ? m[2] : M - 1 - m[3];
    int G = D < M ? m[4] : M - 1 - m[5];
    int H = ABD < M ? m[6] : M - 1 - m[7];
    int64_t r4 = E + (int64_t)F * s->g2[C], r5 = G + (int64_t)H * s->g2[D];
    int64_t r2 = r4, r3 = r5;
    for (int p = 0; p < C; p++) r2 += (int64_t)s->g2[p] * s->g2[B - p];
    for (int p = 0; p < D; p++) r3 += (int64_t)s->g2[p] * s->g2[A - B - p];
    int64_t r1 = r2 + r3 * s->g4[B];
    int64_t r0 = r1 + (int64_t)s->z8[A];
    for (int p = 0; p < B; p++) r0 += (int64_t)s->g4[p] * s->g4[A - p];
    *out = (uint32_t)r0;
    return r0 >= 0 && r0 < (int64_t)1 << 32;
}

/* the I3 bits of a frame with K = 0: c bits, the first c - 8 groups carry I3 */
static int groups_with_i3(int nbits) { int g = nbits - 8; return g < 0 ? 0 : g > 4 ? 4 : g; }

/* ---------------- encoder ---------------- */
static shell_t enc_shell;   /* one encoder per modem: tables shared */
static int enc_shell_m = -1;
static shell_t dec_shell;
static int dec_shell_m = -1;

void v34_enc_init(v34_enc_t *e, const v34_params_t *p, bool call_modem, v34_get_bit_fn fn, void *user)
{
    v34_tables_init();
    memset(e, 0, sizeof *e);
    e->p = *p;
    e->get_bit = fn;
    e->user = user;
    v34_scr_init(&e->scr, call_modem);
    if (enc_shell_m != p->M) { shell_build(&enc_shell, p->M); enc_shell_m = p->M; }
}

void v34_enc_reset(v34_enc_t *e)
{
    e->scr.reg = 0;
    e->z = e->y0 = e->conv = 0;
    memset(e->x, 0, sizeof e->x);
    e->c[0] = e->c[1] = e->pv[0] = e->pv[1] = 0;
    e->mf = e->df = e->swp_acc = e->v0_idx = 0;
}

void v34_enc_start_b1(v34_enc_t *e)
{
    v34_enc_reset(e);
    e->df = e->p.J - 1;
    e->v0_idx = 2 * (e->p.J - 1);
}

static int enc_bit(v34_enc_t *e)
{
    int b = e->get_bit ? e->get_bit(e->user) : 1;
    if (b < 0) b = 1;
    return v34_scramble(&e->scr, b);
}

static float round_q7(float v)           /* to multiples of 2^-7, ties to the smaller magnitude */
{
    float a = fabsf(v) * 128.0f;
    float r = ceilf(a - 0.5f);
    return copysignf(r / 128.0f, v);
}

static float quant_c(float v, float step)  /* to multiples of step, ties to the smaller magnitude */
{
    float a = fabsf(v) / step;
    float r = ceilf(a - 0.5f);
    return copysignf(r * step, v);
}

void v34_enc_frame(v34_enc_t *e, cf_t out[8])
{
    const v34_params_t *p = &e->p;
    int high;
    e->swp_acc += p->r;
    if (e->swp_acc >= p->P) { e->swp_acc -= p->P; high = 1; } else high = 0;
    int nb = high ? p->b : p->b - 1;
    int ring[8] = { 0 };
    int I[4][3] = { { 0 } }, Q[8] = { 0 };
    if (p->K > 0) {
        uint32_t r0 = 0;
        int kb = high ? p->K : p->K - 1;
        for (int i = 0; i < kb; i++) r0 |= (uint32_t)enc_bit(e) << i;
        shell_map(&enc_shell, r0, ring);
        for (int j = 0; j < 4; j++) {
            for (int k = 0; k < 3; k++) I[j][k] = enc_bit(e);
            for (int k = 0; k < 2; k++) for (int i = 0; i < p->q; i++) Q[2 * j + k] |= enc_bit(e) << i;
        }
    } else {
        int g3 = groups_with_i3(nb);
        for (int j = 0; j < 4; j++) {
            I[j][0] = enc_bit(e);
            I[j][1] = enc_bit(e);
            I[j][2] = j < g3 ? enc_bit(e) : 0;
        }
    }
    const float step = p->b >= 56 ? 4.0f : 2.0f;
    int s2d[2] = { 0, 0 }, u0 = 0;
    for (int n = 0; n < 8; n++) {
        int j = n >> 1, k = n & 1;
        int idx = (ring[n] << p->q) + Q[n];
        if (idx > 415) idx = 415;
        int vx = v34_qsc[idx][0], vy = v34_qsc[idx][1];
        int rot;
        if (!k) { e->z = (e->z + I[j][1] + 2 * I[j][2]) & 3; rot = e->z; }
        else rot = (e->z + 2 * I[j][0] + u0) & 3;
        rot_cw(&vx, &vy, rot);
        float yr = (float)vx + e->c[0], yi = (float)vy + e->c[1];
        float xr = yr - e->pv[0], xi = yi - e->pv[1];
        out[n] = cf_make(xr, xi);
        s2d[k] = subset_label((int)lrintf(yr), (int)lrintf(yi));
        /* precoder: p(n+1) from x(n), x(n-1), x(n-2) */
        e->x[2][0] = e->x[1][0]; e->x[2][1] = e->x[1][1];
        e->x[1][0] = e->x[0][0]; e->x[1][1] = e->x[0][1];
        e->x[0][0] = xr; e->x[0][1] = xi;
        float qr = 0, qi = 0;
        for (int i = 0; i < 3; i++) {
            qr += e->x[i][0] * e->h[i][0] - e->x[i][1] * e->h[i][1];
            qi += e->x[i][0] * e->h[i][1] + e->x[i][1] * e->h[i][0];
        }
        float cprev_r = e->c[0], cprev_i = e->c[1];
        e->pv[0] = round_q7(qr); e->pv[1] = round_q7(qi);
        e->c[0] = quant_c(e->pv[0], step); e->c[1] = quant_c(e->pv[1], step);
        if (!k) {
            int s1 = ((int)lrintf(cprev_r) + (int)lrintf(cprev_i)) / 2;
            int s2 = ((int)lrintf(e->c[0]) + (int)lrintf(e->c[1])) / 2;
            int c0 = (s1 ^ s2) & 1;
            int v0 = 0;
            if (((e->mf * 8 + n) % (4 * p->P)) == 0) v0 = v0_bit(p, e->v0_idx++);
            u0 = (e->y0 ^ c0 ^ v0) & 1;
        } else {
            int y = cei[s2d[0]][s2d[1]];
#ifdef V34_Y0_SPANDSP
            e->y0 = e->conv & 1;
#endif
            e->conv = e->trellis == 0 ? next16(e->conv, y) : e->trellis == 1 ? next32(e->conv, y) : next64(e->conv, y);
#ifndef V34_Y0_SPANDSP
            e->y0 = e->conv & 1;
#endif
        }
    }
    e->frames++;
    if (++e->mf >= p->P) {
        e->mf = 0;
        e->swp_acc = 0;
        if (++e->df >= p->J) { e->df = 0; e->v0_idx = 0; }
    }
}

/* ---------------- decoder ---------------- */

void v34_dec_init(v34_dec_t *d, const v34_params_t *p, bool far_call, v34_put_bit_fn fn, void *user)
{
    v34_tables_init();
    memset(d, 0, sizeof *d);
    d->p = *p;
    d->put_bit = fn;
    d->user = user;
    v34_scr_init(&d->scr, far_call);
    if (dec_shell_m != p->M) { shell_build(&dec_shell, p->M); dec_shell_m = p->M; }
    v34_dec_reset(d);
}

void v34_dec_reset(v34_dec_t *d)
{
    /* every state allowed at the start: with a 90-degree carrier ambiguity the received sequence
     * is a valid code sequence that began in another state than 0 */
    for (int s = 0; s < 16; s++) d->pm[s] = 0.0f;
    d->tb_pos = d->tb_fill = 0;
    d->half = 0;
    d->z = 0;
    d->mf = d->df = d->swp_acc = d->v0_idx = d->dec_n = 0;
    d->rx_mf = d->rx_df = d->rx_v0_idx = d->rx_4d = 0;
    d->scr.reg = 0;
    d->sym4 = 0;
}

void v34_dec_start_b1(v34_dec_t *d)
{
    v34_dec_reset(d);
    d->mute = d->p.N;                     /* B1 is start-up, not data */
    d->df = d->rx_df = d->p.J - 1;
    d->v0_idx = d->rx_v0_idx = 2 * (d->p.J - 1);
}

static void emit_bits(v34_dec_t *d, uint32_t v, int n)
{
    for (int i = 0; i < n; i++) {
        int b = v34_descramble(&d->scr, (int)((v >> i) & 1));
        if (d->mute > 0) { d->mute--; continue; }
        if (d->put_bit) d->put_bit(d->user, b);
    }
}

/* one decided 4D symbol (points on the grid, U0) into the inverse mapper */
static void dec_inverse(v34_dec_t *d, const int8_t pt[2][2], int u0)
{
    memcpy(d->dpt[2 * d->dec_n], pt[0], 2);
    memcpy(d->dpt[2 * d->dec_n + 1], pt[1], 2);
    d->du0[d->dec_n] = (uint8_t)u0;
    if (++d->dec_n < 4) return;
    d->dec_n = 0;
    const v34_params_t *p = &d->p;
    int high;
    d->swp_acc += p->r;
    if (d->swp_acc >= p->P) { d->swp_acc -= p->P; high = 1; } else high = 0;
    int nb = high ? p->b : p->b - 1;
    int ring[8], Qv[8], I[4][3];
    bool bad = false;
    for (int j = 0; j < 4; j++) {
        int qrot[2];
        for (int k = 0; k < 2; k++) {
            int x = d->dpt[2 * j + k][0], y = d->dpt[2 * j + k][1];
            int r;
            for (r = 0; r < 4; r++) {                     /* v = y rotated back counterclockwise */
                int vx = x, vy = y;
                rot_cw(&vx, &vy, 4 - r);
                if (((vx - 1) & 3) == 0 && ((vy - 1) & 3) == 0) { x = vx; y = vy; break; }
            }
            qrot[k] = r & 3;
            int ix = (x - 1) / 4 + 11, iy = (y - 1) / 4 + 11;
            int idx = (ix >= 0 && ix < 23 && iy >= 0 && iy < 23) ? qsc_inv[ix][iy] : -1;
            if (idx < 0 || idx >= p->L / 4) { bad = true; idx = 0; }
            ring[2 * j + k] = idx >> p->q;
            Qv[2 * j + k] = idx & ((1 << p->q) - 1);
        }
        int di = (qrot[0] - d->z) & 3;
        d->z = qrot[0];
        I[j][1] = di & 1;
        I[j][2] = di >> 1;
        int t = (qrot[1] - qrot[0] - d->du0[j]) & 3;
        if (t & 1) bad = true;
        I[j][0] = t >> 1;
    }
    if (p->K > 0) {
        uint32_t r0;
        if (!shell_unmap(&dec_shell, ring, &r0)) { bad = true; r0 = 0; }
        if (!high && ((r0 >> (p->K - 1)) & 1)) bad = true;
        emit_bits(d, r0, high ? p->K : p->K - 1);
        for (int j = 0; j < 4; j++) {
            emit_bits(d, (uint32_t)(I[j][0] | (I[j][1] << 1) | (I[j][2] << 2)), 3);
            emit_bits(d, (uint32_t)Qv[2 * j], p->q);
            emit_bits(d, (uint32_t)Qv[2 * j + 1], p->q);
        }
    } else {
        int g3 = groups_with_i3(nb);
        for (int j = 0; j < 4; j++) emit_bits(d, (uint32_t)(I[j][0] | (I[j][1] << 1) | (I[j][2] << 2)), j < g3 ? 3 : 2);
    }
    d->frames++;
    if (bad) d->bad_frames++;
    if (++d->mf >= p->P) {
        d->mf = 0;
        d->swp_acc = 0;
        if (++d->df >= p->J) { d->df = 0; d->v0_idx = 0; }
    }
}

/* nearest odd-grid point with each subset label */
static void nearest_by_subset(cf_t r, float dist[8], int8_t pt[8][2])
{
    for (int a = 0; a < 8; a++) dist[a] = 1e30f;
    int cx = 2 * (int)floorf(r.re / 2.0f) + 1, cy = 2 * (int)floorf(r.im / 2.0f) + 1;
    for (int dx = -4; dx <= 4; dx += 2)
        for (int dy = -4; dy <= 4; dy += 2) {
            int x = cx + dx, y = cy + dy;
            if (x > 45) x -= 8;
            if (x < -45) x += 8;
            if (y > 45) y -= 8;
            if (y < -45) y += 8;
            float e = (r.re - (float)x) * (r.re - (float)x) + (r.im - (float)y) * (r.im - (float)y);
            int a = subset_label(x, y);
            if (e < dist[a]) { dist[a] = e; pt[a][0] = (int8_t)x; pt[a][1] = (int8_t)y; }
        }
}

void v34_dec_point(v34_dec_t *d, cf_t r, cf_t *slicer)
{
    /* immediate decision for the equalizer: the nearest grid point */
    float nx = 2.0f * floorf(r.re / 2.0f) + 1.0f, ny = 2.0f * floorf(r.im / 2.0f) + 1.0f;
    float lim = 45.0f;
    if (nx > lim) nx = lim;
    if (nx < -lim) nx = -lim;
    if (ny > lim) ny = lim;
    if (ny < -lim) ny = -lim;
    if (slicer) *slicer = cf_make(nx, ny);
    d->mse += (((r.re - nx) * (r.re - nx) + (r.im - ny) * (r.im - ny)) - d->mse) * 0.01f;

    if (!d->half) { d->r2d = r; d->half = 1; return; }
    d->half = 0;
    /* V0 of this 4D symbol */
    int v0 = 0;
    if (((d->rx_mf * 4 + d->rx_4d) % (2 * d->p.P)) == 0) v0 = v0_bit(&d->p, d->rx_v0_idx++);
    if (++d->rx_4d == 4) {
        d->rx_4d = 0;
        if (++d->rx_mf >= d->p.P) { d->rx_mf = 0; if (++d->rx_df >= d->p.J) { d->rx_df = 0; d->rx_v0_idx = 0; } }
    }
    float da[8], db[8];
    int8_t pa[8][2], pb[8][2];
    nearest_by_subset(d->r2d, da, pa);
    nearest_by_subset(r, db, pb);
    /* best pair for each (U0, Y2Y1) */
    float best[2][4];
    uint8_t bs0[2][4], bs1[2][4];
    for (int u = 0; u < 2; u++) for (int g = 0; g < 4; g++) best[u][g] = 1e30f;
    for (int s0 = 0; s0 < 8; s0++)
        for (int s1 = 0; s1 < 8; s1++) {
            int u = (s0 ^ s1) & 1, g = cei[s0][s1] & 3;
            float m = da[s0] + db[s1];
            if (m < best[u][g]) { best[u][g] = m; bs0[u][g] = (uint8_t)s0; bs1[u][g] = (uint8_t)s1; }
        }
    float npm[16];
    for (int s = 0; s < 16; s++) npm[s] = 1e30f;
    int pos = d->tb_pos;
    for (int s = 0; s < 16; s++) {
        if (d->pm[s] > 1e29f) continue;
#ifdef V34_Y0_SPANDSP
        int y0 = (s >> 3) & 1;
#else
        int y0 = s & 1;
#endif
        int u = y0 ^ v0;
        for (int g = 0; g < 4; g++) {
            int ns = next16(s, g);
            float m = d->pm[s] + best[u][g];
            if (m < npm[ns]) {
                npm[ns] = m;
                d->tb[pos][ns].prev = (uint8_t)s;
                d->tb[pos][ns].s0 = (uint8_t)(bs0[u][g] | (u << 4));
                d->tb[pos][ns].s1 = bs1[u][g];
                memcpy(d->tb[pos][ns].pt[0], pa[bs0[u][g]], 2);
                memcpy(d->tb[pos][ns].pt[1], pb[bs1[u][g]], 2);
            }
        }
    }
    float mn = 1e30f;
    int bst = 0;
    for (int s = 0; s < 16; s++) if (npm[s] < mn) { mn = npm[s]; bst = s; }
    for (int s = 0; s < 16; s++) d->pm[s] = npm[s] - mn;
    d->tb_pos = (pos + 1) % V34_TB;
    if (d->tb_fill < V34_TB) { d->tb_fill++; if (d->tb_fill < V34_TB) return; }
    /* trace back to the oldest symbol in the window and hand it to the inverse mapper */
    int st = bst, p = pos;
    for (int i = 0; i < V34_TB - 1; i++) {
        st = d->tb[p][st].prev;
        p = (p + V34_TB - 1) % V34_TB;
    }
    dec_inverse(d, (const int8_t (*)[2])d->tb[p][st].pt, d->tb[p][st].s0 >> 4);
    d->sym4++;
}
