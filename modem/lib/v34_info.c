#include "v34_info.h"
#include <math.h>
#include <string.h>

/* ================================ frames ================================ */

typedef struct { uint8_t *b; int n; } bw_t;

static void put(bw_t *w, uint32_t v, int nbits)            /* LSB first */
{
    for (int i = 0; i < nbits; i++) w->b[w->n++] = (uint8_t)((v >> i) & 1);
}

static uint32_t get(const uint8_t *b, int *pos, int nbits)
{
    uint32_t v = 0;
    for (int i = 0; i < nbits; i++) v |= (uint32_t)(b[(*pos)++] & 1) << i;
    return v;
}

uint16_t v34_info_crc(const uint8_t *bits, int first, int last)
{
    uint16_t crc = 0xFFFF;
    for (int i = first; i <= last; i++)
        crc = ((bits[i] ^ crc) & 1) ? (uint16_t)((crc >> 1) ^ 0x8408) : (uint16_t)(crc >> 1);
    return crc;
}

static int finish(bw_t *w)
{
    uint16_t crc = v34_info_crc(w->b, 12, w->n - 1);
    put(w, crc, 16);
    put(w, 0xF, 4);
    return w->n;
}

int v34_info_length(v34_info_kind_t k) { return k == V34_INFO0 ? 49 : k == V34_INFO1C ? 109 : 70; }

#define FILL_AND_SYNC 0x4EF          /* 1111 then 01110010, first in time = LSB */

int v34_info0_build(const v34_info0_t *in, uint8_t *bits)
{
    bw_t w = { bits, 0 };
    put(&w, FILL_AND_SYNC, 12);
    put(&w, in->r2743, 1); put(&w, in->r2800, 1); put(&w, in->r3429, 1);
    put(&w, in->r3000_low, 1); put(&w, in->r3000_high, 1);
    put(&w, in->r3200_low, 1); put(&w, in->r3200_high, 1);
    put(&w, in->allow_3429, 1);
    put(&w, in->power_reduction, 1);
    put(&w, (uint32_t)in->max_rate_diff, 3);
    put(&w, in->cme, 1);
    put(&w, in->c1664, 1);
    put(&w, (uint32_t)in->clock_source, 2);
    put(&w, in->ack, 1);
    return finish(&w);
}

int v34_info1c_build(const v34_info1c_t *in, uint8_t *bits)
{
    bw_t w = { bits, 0 };
    put(&w, FILL_AND_SYNC, 12);
    put(&w, (uint32_t)in->power_red, 3);
    put(&w, (uint32_t)in->add_power_red, 3);
    put(&w, (uint32_t)in->md, 7);
    for (int i = 0; i < 6; i++) {
        put(&w, in->rate[i].high_carrier, 1);
        put(&w, (uint32_t)in->rate[i].preemph, 4);
        put(&w, (uint32_t)in->rate[i].max_rate, 4);
    }
    put(&w, (uint32_t)in->freq_offset & 0x3FF, 10);
    return finish(&w);
}

int v34_info1a_build(const v34_info1a_t *in, uint8_t *bits)
{
    bw_t w = { bits, 0 };
    put(&w, FILL_AND_SYNC, 12);
    put(&w, (uint32_t)in->power_red, 3);
    put(&w, (uint32_t)in->add_power_red, 3);
    put(&w, (uint32_t)in->md, 7);
    put(&w, in->high_carrier, 1);
    put(&w, (uint32_t)in->preemph, 4);
    put(&w, (uint32_t)in->max_rate, 4);
    put(&w, (uint32_t)in->rate_a_to_c, 3);
    put(&w, (uint32_t)in->rate_c_to_a, 3);
    put(&w, (uint32_t)in->freq_offset & 0x3FF, 10);
    return finish(&w);
}

static int sext10(uint32_t v) { return (v & 0x200) ? (int)v - 1024 : (int)v; }

void v34_info0_parse(const uint8_t *b, v34_info0_t *o)
{
    int p = 12;
    o->r2743 = get(b, &p, 1); o->r2800 = get(b, &p, 1); o->r3429 = get(b, &p, 1);
    o->r3000_low = get(b, &p, 1); o->r3000_high = get(b, &p, 1);
    o->r3200_low = get(b, &p, 1); o->r3200_high = get(b, &p, 1);
    o->allow_3429 = get(b, &p, 1);
    o->power_reduction = get(b, &p, 1);
    o->max_rate_diff = (int)get(b, &p, 3);
    o->cme = get(b, &p, 1);
    o->c1664 = get(b, &p, 1);
    o->clock_source = (int)get(b, &p, 2);
    o->ack = get(b, &p, 1);
}

void v34_info1c_parse(const uint8_t *b, v34_info1c_t *o)
{
    int p = 12;
    o->power_red = (int)get(b, &p, 3);
    o->add_power_red = (int)get(b, &p, 3);
    o->md = (int)get(b, &p, 7);
    for (int i = 0; i < 6; i++) {
        o->rate[i].high_carrier = get(b, &p, 1);
        o->rate[i].preemph = (int)get(b, &p, 4);
        o->rate[i].max_rate = (int)get(b, &p, 4);
    }
    o->freq_offset = sext10(get(b, &p, 10));
}

void v34_info1a_parse(const uint8_t *b, v34_info1a_t *o)
{
    int p = 12;
    o->power_red = (int)get(b, &p, 3);
    o->add_power_red = (int)get(b, &p, 3);
    o->md = (int)get(b, &p, 7);
    o->high_carrier = get(b, &p, 1);
    o->preemph = (int)get(b, &p, 4);
    o->max_rate = (int)get(b, &p, 4);
    o->rate_a_to_c = (int)get(b, &p, 3);
    o->rate_c_to_a = (int)get(b, &p, 3);
    o->freq_offset = sext10(get(b, &p, 10));
}

void v34_info_rx_init(v34_info_rx_t *r, v34_info_kind_t expect)
{
    memset(r, 0, sizeof(*r));
    r->expect = expect;
}

/* Sliding-window framer. The fill+sync pattern can also occur inside a
 * frame's payload (it does in typical INFO1c contents), so instead of
 * locking onto the first sync seen, every bit position is tested: do the
 * last <length> bits start with fill+sync, end with fill, and pass the CRC? */
bool v34_info_rx_bit(v34_info_rx_t *r, int bit)
{
    int len = v34_info_length(r->expect);
    r->win[r->wpos] = (uint8_t)(bit & 1);
    r->wpos = (r->wpos + 1) % V34_INFO_MAX_BITS;
    if (r->filled < V34_INFO_MAX_BITS) r->filled++;
    if (r->filled < len) return false;
    int start = (r->wpos - len + V34_INFO_MAX_BITS) % V34_INFO_MAX_BITS;
    for (int i = 0; i < 12; i++)
        if (r->win[(start + i) % V34_INFO_MAX_BITS] != ((FILL_AND_SYNC >> i) & 1)) return false;
    for (int i = 0; i < len; i++) r->bits[i] = r->win[(start + i) % V34_INFO_MAX_BITS];
    for (int i = len - 4; i < len; i++) if (!r->bits[i]) return false;           /* trailing fill */
    int crc_pos = len - 20, p = crc_pos;
    uint16_t got = (uint16_t)get(r->bits, &p, 16);
    if (got == v34_info_crc(r->bits, 12, crc_pos - 1)) return true;
    r->crc_errors++;
    return false;
}

/* ================================ DPSK 600 bit/s ================================ */

#define BAUD 600
#define SYM_UNITS 40                     /* 24 kHz grid: one symbol = 40, one sample = 3 */
#define TX_TAB (SYM_UNITS * DPSK_SPAN)
#define TH (8000.0f / (2.0f * BAUD))

static float dpsk_pulse[TX_TAB], dpsk_mf[DPSK_MF_TAPS];
static bool dpsk_ready;

static void dpsk_tables(void)
{
    if (dpsk_ready) return;
    dsp_init();
    for (int i = 0; i < TX_TAB; i++) dpsk_pulse[i] = dsp_rrc((float)(i - TX_TAB / 2) / SYM_UNITS, 0.75f);
    float sum = 0, sps = 8000.0f / BAUD;
    for (int i = 0; i < DPSK_MF_TAPS; i++) { dpsk_mf[i] = dsp_rrc((float)(i - DPSK_MF_TAPS / 2) / sps, 0.75f); sum += dpsk_mf[i]; }
    for (int i = 0; i < DPSK_MF_TAPS; i++) dpsk_mf[i] *= 2.0f / sum;
    dpsk_ready = true;
}

void dpsk_tx_init(dpsk_tx_t *t, float hz, float dbfs, dpsk_get_bit_fn fn, void *user)
{
    dpsk_tables();
    memset(t, 0, sizeof(*t));
    t->inc = dsp_hz_to_phase_inc(hz);
    t->gain = dsp_db_to_amp(dbfs);
    t->level = 1.0f;
    t->get_bit = fn;
    t->user = user;
    t->on = true;
}

float dpsk_tx_sample(dpsk_tx_t *t)
{
    t->u += 3;
    if (t->u >= SYM_UNITS) {
        t->u -= SYM_UNITS;
        int b = t->get_bit ? t->get_bit(t->user) : 1;
        if (b < 0) b = 1;
        if (b) t->level = -t->level;             /* 1 = 180 degree phase change */
        t->head = (t->head + 1) % DPSK_SPAN;
        t->sym[t->head] = t->on ? t->level : 0;
    }
    float re = 0;
    int k = t->head;
    for (int j = 0; j < DPSK_SPAN; j++) {
        re += t->sym[k] * dpsk_pulse[t->u + SYM_UNITS * j];
        k = (k == 0) ? DPSK_SPAN - 1 : k - 1;
    }
    float y = re * dsp_cos(t->ph) * t->gain;
    t->ph += t->inc;
    return y;
}

void dpsk_rx_init(dpsk_rx_t *r, float hz, dpsk_put_bit_fn fn, void *user)
{
    dpsk_tables();
    memset(r, 0, sizeof(*r));
    r->inc = dsp_hz_to_phase_inc(hz);
    r->put_bit = fn;
    r->user = user;
    r->tacq_n = -1;
    r->tinc = (uint32_t)(4294967296.0 * BAUD / 8000.0);
}

/* Differential detection needs no carrier recovery: bit = sign of
 * Re(z_k * conj(z_k-1)). Timing: square-law estimate at carrier-on, then Gardner. */
void dpsk_rx_sample(dpsk_rx_t *r, float x)
{
    r->hist[r->pos] = cf_make(x * dsp_cos(r->ph), -x * dsp_sin(r->ph));
    r->ph += r->inc;
    if (++r->pos >= DPSK_MF_TAPS) r->pos = 0;
    cf_t y = cf_make(0, 0);
    int k = r->pos;
    for (int i = 0; i < DPSK_MF_TAPS; i++) {
        y.re += dpsk_mf[i] * r->hist[k].re;
        y.im += dpsk_mf[i] * r->hist[k].im;
        if (++k >= DPSK_MF_TAPS) k = 0;
    }
    float p = cf_pow(y);
    r->pow += (p - r->pow) * (1.0f / 64.0f);
    if (!r->carrier) {
        float kn = r->pow < r->noise ? (1.0f / 64.0f) : (1.0f / 16384.0f);
        r->noise += (r->pow - r->noise) * kn;
        r->on_count = (r->pow > 200.0f * 200.0f && r->pow > 8.0f * r->noise) ? r->on_count + 1 : 0;
        if (r->on_count > 64) {
            r->carrier = true;
            r->off_count = 0;
            r->agc = 1.0f / sqrtf(r->pow);
            r->tacq_n = 0;
            r->tacq = cf_make(0, 0);
        }
    } else {
        r->off_count = (r->pow < 120.0f * 120.0f) ? r->off_count + 1 : 0;
        if (r->off_count > 128) { r->carrier = false; r->on_count = 0; r->noise = r->pow; }
        r->agc += (1.0f / sqrtf(r->pow + 1.0f) - r->agc) * (1.0f / 512.0f);
    }
    y = cf_scale(y, r->agc);
    /* continuous square-law timing estimate (the power peaks at the symbol centres): it
     * catches the Gardner loop when it hangs near half a symbol off, as after L1/L2 */
    {
        float py = cf_pow(y);
        r->tlk.re += (py * dsp_cos(r->tph) - r->tlk.re) * (1.0f / 256.0f);
        r->tlk.im += (-py * dsp_sin(r->tph) - r->tlk.im) * (1.0f / 256.0f);
        r->tph += r->tinc;
    }
    if (r->carrier && r->tacq_n >= 0) {
        const float sps = 8000.0f / BAUD;
        uint32_t ph = (uint32_t)(int64_t)((float)r->tacq_n / sps * 4294967296.0f);
        float py = cf_pow(y);
        r->tacq.re += py * dsp_cos(ph);
        r->tacq.im -= py * dsp_sin(ph);
        if (++r->tacq_n >= 160) {
            float tau = -atan2f(r->tacq.im, r->tacq.re) * sps / (2.0f * DCM_PI);
            while (tau < 159.0f) tau += sps;
            r->tnext = tau - 159.0f;
            r->half = 0;
            r->tacq_n = -1;
        }
    }
    r->yq[0] = r->yq[1]; r->yq[1] = r->yq[2]; r->yq[2] = r->yq[3]; r->yq[3] = y;
    r->tnext -= 1.0f;
    if (r->tnext < -1.0f) {
        float mu = r->tnext + 2.0f;
        cf_t a = r->yq[0], b = r->yq[1], c = r->yq[2], d = r->yq[3], v;
        v.re = (((-a.re / 6 + b.re / 2 - c.re / 2 + d.re / 6) * mu + (a.re / 2 - b.re + c.re / 2)) * mu + (-a.re / 3 - b.re / 2 + c.re - d.re / 6)) * mu + b.re;
        v.im = (((-a.im / 6 + b.im / 2 - c.im / 2 + d.im / 6) * mu + (a.im / 2 - b.im + c.im / 2)) * mu + (-a.im / 3 - b.im / 2 + c.im - d.im / 6)) * mu + b.im;
        r->tnext += TH;
        r->half ^= 1;
        if (r->half) {
            if (r->carrier && r->tacq_n < 0) {
                /* where this decision sits in the symbol (2^32 = one symbol) against the peak;
                 * tph already moved on by one sample, the decision lies 2 - mu samples back */
                uint32_t dph = r->tph - (uint32_t)((3.0f - mu) * (float)r->tinc);
                uint32_t peak = (uint32_t)(int32_t)(atan2f(-r->tlk.im, r->tlk.re) * (2147483648.0f / DCM_PI));
                float off = (float)(int32_t)(dph - peak) / 4294967296.0f;     /* -0.5 .. 0.5 symbol */
                r->slip_n = (off > 0.25f || off < -0.25f) ? r->slip_n + 1 : 0;
                if (r->slip_n >= 8) {
                    r->tnext -= off * (8000.0f / BAUD);
                    r->slip_n = 0;
                }
                cf_t dif = cf_sub(r->prev, v);
                float e = dif.re * r->mid.re + dif.im * r->mid.im;
                if (e > 2) e = 2;
                if (e < -2) e = -2;
                r->tnext += 0.05f * e;
                float dot = v.re * r->prev.re + v.im * r->prev.im;
                if (r->put_bit) r->put_bit(r->user, dot < 0 ? 1 : 0);
            }
            r->prev = v;
        } else {
            r->mid = v;
        }
    }
}
