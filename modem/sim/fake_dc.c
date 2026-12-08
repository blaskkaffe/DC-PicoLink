#include "fake_dc.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

long dc_now;

/* ---------------- fake Dreamcast ---------------- */
bool dc_in_data(dc_t *d) { return d->use34 ? d->m34.state == V34_DATA : d->use32 ? d->m32.state == V32_DATA : d->m.state == V22_DATA; }

static int dc_get_byte(void *u)
{
    dc_t *d = u;
    if (!dc_in_data(d)) return -1;
    if (d->src) return d->src(d->io_user);
    if (!d->payload[d->sent]) return -1;
    return (uint8_t)d->payload[d->sent++];
}
static void dc_put_byte(void *u, uint8_t b)
{
    dc_t *d = u;
    if (d->sink) { d->sink(d->io_user, b); return; }
    if (d->ngot < 4095) d->got[d->ngot++] = (char)b;
}
static int dc_get_bit(void *u) { return async_tx_bit(&((dc_t *)u)->atx); }
static void dc_put_bit(void *u, int b) { async_rx_bit(&((dc_t *)u)->arx, b); }
static void dc_status(void *u, v22_state_t s, int rate)
{
    dc_t *d = u;
    if (s == V22_DATA) {
        d->connected_rate = rate;
        if (!d->quiet) printf("  %7.3f s  [DC]   modem CONNECT %d\n", dc_now / 8000.0, rate);
    }
}

static void dc_status32(void *u, v32_state_t s, int rate)
{
    dc_t *d = u;
    if (s == V32_DATA) {
        d->connected_rate = rate;
        if (!d->quiet) printf("  %7.3f s  [DC]   modem CONNECT %d (V.32bis)\n", dc_now / 8000.0, rate);
    }
}

static void dc_modem_start(dc_t *d)
{
    if (d->use_v8 && !d->v8_done) { v8_start(&d->v8); return; }
    if (d->use32) v32_start(&d->m32); else v22_start(&d->m);
}
static void dc_modem_process(dc_t *d, const int16_t *rx, int16_t *tx, int n)
{
    if (d->use_v8 && !d->v8_done) {
        v8_process(&d->v8, rx, tx, n);
        if (d->v8.state == V8_DONE) {
            if (!d->quiet) printf("  %7.3f s  [DC]   V.8 selected %s\n", dc_now / 8000.0, v8_mod_name(d->v8.selected));
            d->v8_done = true;
            d->use34 = d->v8.selected == V8_MOD_V34;
            d->use32 = d->v8.selected == V8_MOD_V32;
            if (d->use34) v34_start(&d->m34);
            else if (d->use32) v32_start(&d->m32);
            else { v22_start(&d->m); }
        }
        return;
    }
    if (d->use34) v34_process(&d->m34, rx, tx, n);
    else if (d->use32) v32_process(&d->m32, rx, tx, n); else v22_process(&d->m, rx, tx, n);
}

static void dc_log34(void *u, const char *msg)
{
    dc_t *d = u;
    if (!d->quiet && getenv("DCLOG")) printf("  %7.3f s  [DC]   %s\n", dc_now / 8000.0, msg);
}

static void dc_status34(void *u, v34_state_t s, int rate)
{
    dc_t *d = u;
    if (s == V34_DATA) {
        d->connected_rate = rate;
        if (!d->quiet) printf("  %7.3f s  [DC]   modem CONNECT %d (V.34)\n", dc_now / 8000.0, rate);
    } else if (s == V34_FAILED && !d->quiet) printf("  %7.3f s  [DC]   V.34 failed: %s\n", dc_now / 8000.0, d->m34.why);
}

void dc_configure(dc_t *d, bool use32, int v32_rates, int v22_max_rate)
{
    d->use32 = use32;
    v32_config_t c32 = d->m32.cfg;               /* copies: the init functions clear the state */
    c32.rates = v32_rates;
    v32_init(&d->m32, &c32);
    v22_config_t c22 = d->m.cfg;
    c22.max_rate = v22_max_rate;
    v22_init(&d->m, &c22);
    d->use_v8 = false;
    d->use34 = false;
}

/* V.34 through V.8 (only V.34 offered), the caller's rates limited to min..max */
void dc_configure_v34(dc_t *d, int min_rate, int max_rate)
{
    v8_config_t v8c = d->v8.cfg;
    v8c.modulations = V8_MOD_V34;
    v8_init(&d->v8, &v8c);
    v34_config_t c34 = d->m34.cfg;
    c34.min_rate = min_rate;
    c34.max_rate = max_rate;
    v34_init(&d->m34, &c34);
    d->use_v8 = true;
    d->v8_done = false;
}

void dc_hangup(dc_t *d)
{
    d->offhook = false;
    d->st = DC_DONE;
    v32_stop(&d->m32);
    v22_stop(&d->m);
    v34_stop(&d->m34);
}

void dc_init(dc_t *d, int mode, bool use32, bool use_v8)
{
    memset(d, 0, sizeof(*d));
    d->mode = mode;
    d->number = "0123456789";
    d->payload = "~}#!}!}!} }4}\"}&} } } } }%}&\\x9a}'}\"}(}\"~ Hello from the Dreamcast! 0123456789 "
                 "The quick brown fox jumps over the lazy dog.";
    tonedet_init(&d->dt, 425.0f, 160);
    async_tx_init(&d->atx, dc_get_byte, d);
    async_rx_init(&d->arx, dc_put_byte, d);
    v22_config_t c = { .role = V22_CALL, .max_rate = 2400, .tx_dbfs = -10.0f,
                       .get_bit = dc_get_bit, .put_bit = dc_put_bit, .status = dc_status, .user = d };
    v22_init(&d->m, &c);
    d->use32 = use32;
    v32_config_t c32 = { .role = V32_CALL, .rates = V32_RATE_ALL, .tx_dbfs = -10.0f, .echo_bulk = -1,
                         .get_bit = dc_get_bit, .put_bit = dc_put_bit, .status = dc_status32, .user = d };
    v32_init(&d->m32, &c32);
    d->use_v8 = use_v8;
    v8_config_t v8c = { .role = V8_CALL, .modulations = V8_MOD_V34 | V8_MOD_V32 | V8_MOD_V22, .tx_dbfs = -10.0f, .lapm = true };
    v8_init(&d->v8, &v8c);
    v34_config_t c34 = { .role = V34_CALL, .min_rate = 2400, .max_rate = 33600, .tx_dbfs = getenv("DCTXDB") ? (float)atof(getenv("DCTXDB")) : -10.0f, .echo_bulk = -1,
                         .p1_silence_ms = 0, .get_bit = dc_get_bit, .put_bit = dc_put_bit, .status = dc_status34, .log = dc_log34, .user = d };
    v34_init(&d->m34, &c34);
    d->hold_ms = 1000;
    d->dial_dbfs = -8.0f;
    d->dt_ratio = 0.6f;
}

/* Runs one block of the Dreamcast; returns its hook state. */
void dc_run(dc_t *d, const int16_t *rx, int16_t *tx, int n)
{
    d->t += n;
    switch (d->st) {
    case DC_IDLE:
        memset(tx, 0, sizeof(int16_t) * n);
        if (d->manual_start ? d->go : d->t >= 4000) { d->go = false; d->offhook = true; d->st = DC_WAIT_DIALTONE; d->t = 0;
            if (!d->quiet) printf("  %7.3f s  [DC]   off-hook\n", dc_now / 8000.0); }
        break;
    case DC_WAIT_DIALTONE:
        memset(tx, 0, sizeof(int16_t) * n);
        for (int i = 0; i < n; i++) tonedet_sample(&d->dt, rx[i], d->dt_ratio, 200.0f);
        if (d->dt.hits >= 15 || (d->blind_dial && d->t >= 16000)) {   /* 300 ms of dial tone, or blind after 2 s */
            if (!d->quiet) printf("  %7.3f s  [DC]   dial tone heard, dialling (%s)\n", dc_now / 8000.0,
                   d->mode == 0 ? "DTMF" : d->mode == 1 ? "pulse" : "blind");
            d->st = d->mode == 2 ? DC_MODEM : DC_DIAL;
            d->t = 0;
            if (d->mode == 2) dc_modem_start(d);
        }
        break;
    case DC_DIAL: {
        const int on = d->mode == 0 ? 560 : 0, off = d->mode == 0 ? 560 : 0;   /* 70 ms / 70 ms */
        memset(tx, 0, sizeof(int16_t) * n);
        if (d->mode == 0) {
            if (d->phase == 0) { tonegen_dtmf(&d->gen, d->number[d->digit], d->dial_dbfs); d->phase = 1; d->t = 0; }
            if (d->phase == 1) {
                for (int i = 0; i < n; i++) tx[i] = dsp_sat16(tonegen_next(&d->gen));
                if (d->t >= on) { d->phase = 2; d->t = 0; }
            } else if (d->phase == 2 && d->t >= off) {
                d->phase = 0;
                if (!d->number[++d->digit]) { d->st = DC_MODEM; dc_modem_start(d); }
            }
        } else {
            /* pulse: 10 pps, 60 ms break / 40 ms make, 700 ms between digits */
            int pulses = d->number[d->digit] == '0' ? 10 : d->number[d->digit] - '0';
            int pos = d->t / 8;                            /* ms within this digit */
            int train = pulses * 100;
            if (pos < train) d->offhook = (pos % 100) >= 60;
            else d->offhook = true;
            if (pos >= train + 700) {
                d->t = 0;
                if (!d->number[++d->digit]) { d->st = DC_MODEM; dc_modem_start(d); }
            }
        }
        break;
    }
    case DC_MODEM:
        dc_modem_process(d, rx, tx, n);
        if (!d->src && d->sent > 0 && !d->payload[d->sent] && d->ngot >= d->sent && d->t > d->hold_ms * 8) {
            d->offhook = false;
            d->st = DC_DONE;
            if (!d->quiet) printf("  %7.3f s  [DC]   hangs up\n", dc_now / 8000.0);
        }
        break;
    case DC_DONE:
        memset(tx, 0, sizeof(int16_t) * n);
        if (d->manual_start) { d->st = DC_IDLE; d->t = 0; d->digit = 0; d->phase = 0; d->dt.hits = 0; d->v8_done = false; d->connected_rate = 0; }
        break;
    }
}

