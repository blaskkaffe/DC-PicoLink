/*
 * End-to-end call simulation: a fake Dreamcast (off-hook, waits for dial
 * tone, dials, V.22bis call modem) against the line controller (dial tone,
 * digit collection, answer, data FIFOs). The "host" side echoes every byte it
 * reads back to the Dreamcast, like a loopback server.
 *
 * usage: test_e2e [dtmf|pulse|blind] [snr_db] [ppm] [dump.raw|-] [v22|v32] [v8]
 * v8: the line answers with V.8 and the fake Dreamcast negotiates with V.8 first.
 * v8line: the line uses V.8 but the fake Dreamcast does not (must fall back to automode).
 * The fake Dreamcast's modem is V.32bis by default (as the real one), or V.22bis only.
 */
#include "../lib/linectl.h"
#include "channel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define BLK 40
static long now;

/* ---------------- fake Dreamcast ---------------- */
typedef enum { DC_IDLE, DC_WAIT_DIALTONE, DC_DIAL, DC_MODEM, DC_DONE } dc_state_t;

typedef struct {
    dc_state_t st;
    int mode;                 /* 0 dtmf, 1 pulse, 2 blind */
    const char *number;
    int digit, phase, t;
    bool offhook;
    tonedet_t dt;
    tonegen_t gen;
    v22_t m;
    v32_t m32;
    bool use32;
    bool use_v8, v8_done;
    v8_t v8;
    async_tx_t atx;
    async_rx_t arx;
    const char *payload;
    int sent;
    char got[4096];
    int ngot;
    int connected_rate;
} dc_t;

static bool dc_in_data(dc_t *d) { return d->use32 ? d->m32.state == V32_DATA : d->m.state == V22_DATA; }

static int dc_get_byte(void *u)
{
    dc_t *d = u;
    if (!dc_in_data(d) || !d->payload[d->sent]) return -1;
    return (uint8_t)d->payload[d->sent++];
}
static void dc_put_byte(void *u, uint8_t b) { dc_t *d = u; if (d->ngot < 4095) d->got[d->ngot++] = (char)b; }
static int dc_get_bit(void *u) { return async_tx_bit(&((dc_t *)u)->atx); }
static void dc_put_bit(void *u, int b) { async_rx_bit(&((dc_t *)u)->arx, b); }
static void dc_status(void *u, v22_state_t s, int rate)
{
    dc_t *d = u;
    if (s == V22_DATA) {
        d->connected_rate = rate;
        printf("  %7.3f s  [DC]   modem CONNECT %d\n", now / 8000.0, rate);
    }
}

static void dc_status32(void *u, v32_state_t s, int rate)
{
    dc_t *d = u;
    if (s == V32_DATA) {
        d->connected_rate = rate;
        printf("  %7.3f s  [DC]   modem CONNECT %d (V.32bis)\n", now / 8000.0, rate);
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
            printf("  %7.3f s  [DC]   V.8 selected %s\n", now / 8000.0, v8_mod_name(d->v8.selected));
            d->v8_done = true;
            d->use32 = d->v8.selected == V8_MOD_V32;
            if (d->use32) v32_start(&d->m32);
            else { v22_start(&d->m); }
        }
        return;
    }
    if (d->use32) v32_process(&d->m32, rx, tx, n); else v22_process(&d->m, rx, tx, n);
}

static void dc_init(dc_t *d, int mode, bool use32, bool use_v8)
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
}

/* Runs one block of the Dreamcast; returns its hook state. */
static void dc_run(dc_t *d, const int16_t *rx, int16_t *tx, int n)
{
    d->t += n;
    switch (d->st) {
    case DC_IDLE:
        memset(tx, 0, sizeof(int16_t) * n);
        if (d->t >= 4000) { d->offhook = true; d->st = DC_WAIT_DIALTONE; d->t = 0;
            printf("  %7.3f s  [DC]   off-hook\n", now / 8000.0); }
        break;
    case DC_WAIT_DIALTONE:
        memset(tx, 0, sizeof(int16_t) * n);
        for (int i = 0; i < n; i++) tonedet_sample(&d->dt, rx[i], 0.6f, 200.0f);
        if (d->dt.hits >= 15) {                     /* 300 ms of dial tone */
            printf("  %7.3f s  [DC]   dial tone heard, dialling (%s)\n", now / 8000.0,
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
            if (d->phase == 0) { tonegen_dtmf(&d->gen, d->number[d->digit], -8.0f); d->phase = 1; d->t = 0; }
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
        if (d->sent > 0 && !d->payload[d->sent] && d->ngot >= d->sent && d->t > 8000) {
            d->offhook = false;
            d->st = DC_DONE;
            printf("  %7.3f s  [DC]   hangs up\n", now / 8000.0);
        }
        break;
    case DC_DONE:
        memset(tx, 0, sizeof(int16_t) * n);
        break;
    }
}

/* ---------------- host side ---------------- */
static bool connected, onhook_seen;
static int host_echoed;
static char dialled[64];

static void on_event(void *u, line_event_t ev, int arg, const char *str)
{
    (void)u;
    switch (ev) {
    case LEV_STATE:   printf("  %7.3f s  [LINE] %s\n", now / 8000.0, str); break;
    case LEV_DIGIT:   printf("  %7.3f s  [LINE] digit %c\n", now / 8000.0, arg); break;
    case LEV_DIALED:  printf("  %7.3f s  [LINE] dialled \"%s\"\n", now / 8000.0, str); snprintf(dialled, sizeof dialled, "%s", str); break;
    case LEV_CONNECT: printf("  %7.3f s  [LINE] CONNECT %d %s\n", now / 8000.0, arg, str ? str : ""); connected = true; break;
    case LEV_NO_CARRIER: printf("  %7.3f s  [LINE] NO CARRIER\n", now / 8000.0); break;
    case LEV_ONHOOK:  printf("  %7.3f s  [LINE] on-hook\n", now / 8000.0); onhook_seen = true; break;
    default: break;
    }
}

int main(int argc, char **argv)
{
    int mode = 0;
    if (argc > 1 && !strcmp(argv[1], "pulse")) mode = 1;
    if (argc > 1 && !strcmp(argv[1], "blind")) mode = 2;
    float snr = argc > 2 ? atof(argv[2]) : 40;
    float ppm = argc > 3 ? atof(argv[3]) : 50;
    FILE *dump = argc > 4 && strcmp(argv[4], "-") ? fopen(argv[4], "wb") : NULL;   /* raw int16 of our line input */
    FILE *dump_tx = NULL;                                                            /* and of our line output */
    FILE *dump_clean = NULL;
    if (dump) {
        char nm[512];
        snprintf(nm, sizeof nm, "%s.tx", argv[4]); dump_tx = fopen(nm, "wb");
        snprintf(nm, sizeof nm, "%s.clean", argv[4]); dump_clean = fopen(nm, "wb");
    }
    bool use32 = !(argc > 5 && !strcmp(argv[5], "v22"));
    bool use_v8 = argc > 6 && !strcmp(argv[6], "v8");
    bool line_v8 = use_v8 || (argc > 6 && !strcmp(argv[6], "v8line"));   /* v8line: only our side does V.8 */

    static line_t line;
    static dc_t dc;
    line_config_t cfg;
    line_config_defaults(&cfg);
    cfg.event = on_event;
    cfg.v8_enable = line_v8;
    line_init(&line, &cfg);
    dc_init(&dc, mode, use32, use_v8);

    channel_t up, down;                     /* up: Dreamcast -> us, down: us -> Dreamcast */
    channel_init(&up, 3, snr, ppm, 100, 7);
    channel_init(&down, 3, snr, -ppm, 100, 9);
    const float echo = powf(10.0f, -10.0f / 20.0f);   /* hybrid leakage */

    int16_t l_tx[BLK] = { 0 }, d_tx[BLK] = { 0 }, l_rx[BLK], d_rx[BLK];
    float fu[BLK], fd[BLK];
    for (now = 0; now < 8000L * 40 && !onhook_seen; now += BLK) {
        channel_run(&up, d_tx, fu, BLK);
        channel_run(&down, l_tx, fd, BLK);
        for (int i = 0; i < BLK; i++) {
            l_rx[i] = dsp_sat16(fu[i] + echo * l_tx[i]);
            d_rx[i] = dsp_sat16(fd[i] + echo * d_tx[i]);
        }
        if (dump) fwrite(l_rx, sizeof(int16_t), BLK, dump);
        line_process(&line, l_rx, l_tx, BLK, dc.offhook);
        if (dump_tx) fwrite(l_tx, sizeof(int16_t), BLK, dump_tx);
        if (dump_clean) fwrite(line.clean, sizeof(int16_t), BLK, dump_clean);
        dc_run(&dc, d_rx, d_tx, BLK);

        /* host: echo everything back */
        uint8_t buf[64];
        size_t k = line_read(&line, buf, sizeof buf);
        if (k) host_echoed += (int)line_write(&line, buf, k);
    }

    if (dump) fclose(dump);
    if (dump_tx) fclose(dump_tx);
    if (dump_clean) fclose(dump_clean);
    int plen = (int)strlen(dc.payload);
    bool echo_ok = dc.ngot >= plen && memcmp(dc.got, dc.payload, plen) == 0;
    bool number_ok = mode == 2 ? dialled[0] == 0 : strcmp(dialled, dc.number) == 0;
    printf("dialled ok: %s, connected: %s (%d), echo %d/%d bytes %s, on-hook seen: %s\n",
           number_ok ? "yes" : "no", connected ? "yes" : "no", dc.connected_rate, dc.ngot, plen,
           echo_ok ? "match" : "MISMATCH", onhook_seen ? "yes" : "no");
    bool ok = number_ok && connected && echo_ok && onhook_seen;
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
