#include "fsk.h"
#include <string.h>

#define BAUD 300.0f
#define SPB (8000.0f / BAUD)                     /* 26.67 samples per bit */

static void freqs(fsk_channel_t ch, float *mark, float *space)
{
    if (ch == FSK_V21_CH1) { *mark = 980.0f; *space = 1180.0f; }
    else { *mark = 1650.0f; *space = 1850.0f; }
}

void fsk_tx_init(fsk_tx_t *t, fsk_channel_t ch, float dbfs, fsk_get_bit_fn fn, void *user)
{
    dsp_init();
    memset(t, 0, sizeof(*t));
    float m, s;
    freqs(ch, &m, &s);
    t->inc_mark = dsp_hz_to_phase_inc(m);
    t->inc_space = dsp_hz_to_phase_inc(s);
    t->amp = dsp_db_to_amp(dbfs);
    t->get_bit = fn;
    t->user = user;
    t->bit = 1;
    t->t = SPB;                                  /* fetch a bit on the first sample */
    t->on = true;
}

float fsk_tx_sample(fsk_tx_t *t)
{
    if (!t->on) return 0;
    if (t->t >= SPB) {
        t->t -= SPB;
        int b = t->get_bit ? t->get_bit(t->user) : 1;
        if (b < 0) { t->on = false; return 0; }
        t->bit = b;
    }
    t->t += 1.0f;
    float y = t->amp * dsp_sin(t->ph);
    t->ph += t->bit ? t->inc_mark : t->inc_space;  /* phase continuous */
    return y;
}

void fsk_rx_init(fsk_rx_t *r, fsk_channel_t ch, fsk_put_bit_fn fn, void *user)
{
    dsp_init();
    memset(r, 0, sizeof(*r));
    float m, s;
    freqs(ch, &m, &s);
    r->inc_mark = dsp_hz_to_phase_inc(m);
    r->inc_space = dsp_hz_to_phase_inc(s);
    r->put_bit = fn;
    r->user = user;
    float centre = (m + s) * 0.5f;                  /* 1080 or 1750 Hz */
    biquad_bandpass(&r->bp1, centre, 3.0f);
    biquad_bandpass(&r->bp2, centre, 3.0f);
}

/* Non-coherent detector: one-bit sliding correlators at the mark and space
 * frequencies. The sign of |mark|^2 - |space|^2 is the bit. Its zero
 * crossings happen half a bit after each bit boundary (the window is then
 * straddling it), so a digital PLL locks the crossings to phase 0 and the
 * bit is read at phase 0.5, when the window lines up with one whole bit. */
void fsk_rx_sample(fsk_rx_t *r, float x)
{
    x = biquad_run(&r->bp2, biquad_run(&r->bp1, x));
    cf_t vm = cf_make(x * dsp_cos(r->ph_m), -x * dsp_sin(r->ph_m));
    cf_t vs = cf_make(x * dsp_cos(r->ph_s), -x * dsp_sin(r->ph_s));
    r->ph_m += r->inc_mark;
    r->ph_s += r->inc_space;
    r->sm = cf_add(r->sm, cf_sub(vm, r->hm[r->pos]));
    r->ss = cf_add(r->ss, cf_sub(vs, r->hs[r->pos]));
    r->hm[r->pos] = vm;
    r->hs[r->pos] = vs;
    float p = x * x;
    r->pow_sum += p - r->pow_hist[r->pos];
    r->pow_hist[r->pos] = p;
    if (++r->pos >= FSK_WIN) r->pos = 0;

    float pm = cf_pow(r->sm), ps = cf_pow(r->ss);
    /* tone power in the window ~ (A*N/2)^2 for a sine of amplitude A; total
     * window energy is A^2*N/2, so (pm+ps)*2/N ~= energy for a clean tone */
    float tone = (pm + ps) * 2.0f / FSK_WIN;
    bool present = r->pow_sum > FSK_WIN * 100.0f * 100.0f && tone > 0.5f * r->pow_sum;
    r->carrier_count = present ? (r->carrier_count < 400 ? r->carrier_count + 1 : 400) : 0;
    r->carrier = r->carrier_count > 80;          /* 10 ms */

    int soft = pm > ps ? 1 : 0;
    r->baud_phase += 1.0f / SPB;
    if (soft != r->last_soft) {
        float err = r->baud_phase - (r->baud_phase >= 0.5f ? 1.0f : 0.0f);
        r->baud_phase -= 0.4f * err;
        r->last_soft = soft;
    }
    if (r->baud_phase >= 1.0f) r->baud_phase -= 1.0f;
    float prev = r->baud_phase - 1.0f / SPB;
    if (prev < 0.5f && r->baud_phase >= 0.5f && r->carrier && r->put_bit) r->put_bit(r->user, soft);
}
