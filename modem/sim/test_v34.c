/* V.34 start-up and data, our caller against our answerer through the channel model.
 * usage: test_v34 [snr_db] [ppm] [max_rate] [echo_db] [verbose] */
#include "../lib/v34.h"
#include "../lib/async.h"
#include "channel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static long now;
static int verbose;

typedef struct {
    const char *name;
    v34_t m;
    async_tx_t atx;
    async_rx_t arx;
    const char *payload;
    int sent;
    char got[8192];
    int ngot;
} side_t;

static int src_byte(void *u) { side_t *s = u; if (s->m.state != V34_DATA || !s->payload[s->sent]) return -1; return (uint8_t)s->payload[s->sent++]; }
static void sink_byte(void *u, uint8_t b) { side_t *s = u; if (s->ngot < 8191) s->got[s->ngot++] = (char)b; }
static int get_bit(void *u) { return async_tx_bit(&((side_t *)u)->atx); }
static int bitlog_n[2]; static char bitlog[2][400];
static void put_bit(void *u, int b) { side_t *s = u; int w = s->m.cfg.role; if (bitlog_n[w] < 399) bitlog[w][bitlog_n[w]++] = (char)('0' + b); async_rx_bit(&s->arx, b); }
static void on_log(void *u, const char *msg) { if (verbose) printf("  %7.3f s  [%s] %s\n", now / 8000.0, ((side_t *)u)->name, msg); }
static void on_status(void *u, v34_state_t st, int rate)
{
    side_t *s = u;
    printf("  %7.3f s  [%s] %s %d\n", now / 8000.0, s->name, v34_state_name(st), rate);
    if (st == V34_FAILED) printf("  [%s] failed: %s\n", s->name, s->m.why);
}

static void side_init(side_t *s, const char *name, v34_role_t role, int max_rate, const char *payload)
{
    memset(s, 0, sizeof *s);
    s->name = name;
    s->payload = payload;
    async_tx_init(&s->atx, src_byte, s);
    async_rx_init(&s->arx, sink_byte, s);
    v34_config_t c = { .role = role, .min_rate = 2400, .max_rate = max_rate, .tx_dbfs = -12.0f, .echo_bulk = -1,
                       .get_bit = get_bit, .put_bit = put_bit, .status = on_status, .log = on_log, .user = s };
    v34_init(&s->m, &c);
}

int main(int argc, char **argv)
{
    float snr = argc > 1 ? (float)atof(argv[1]) : 40;
    float ppm = argc > 2 ? (float)atof(argv[2]) : 50;
    int max_rate = argc > 3 ? atoi(argv[3]) : 21600;
    float echo_db = argc > 4 ? (float)atof(argv[4]) : -10;
    verbose = argc > 5;
    static side_t a, c;
    const char *pa = "Answer modem says hello. 0123456789 abcdefghijklmnopqrstuvwxyz ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    const char *pc = "~}#!}!}!} }4}\"}&} } Hello from the calling side! The quick brown fox jumps over the lazy dog.";
    side_init(&a, "ANS ", V34_ANSWER, max_rate, pa);
    side_init(&c, "CALL", V34_CALL, max_rate, pc);
    channel_t up, down;
    channel_init(&up, 3, snr, ppm, 60, 7);
    channel_init(&down, 3, snr, -ppm, 60, 9);
    float echo = powf(10.0f, echo_db / 20.0f);
    v34_start(&a.m);
    v34_start(&c.m);
    int16_t atx[40] = { 0 }, ctx[40] = { 0 }, arx[40], crx[40];
    float fu[40], fd[40];
    for (now = 0; now < 8000L * 40; now += 40) {
        channel_run(&up, ctx, fu, 40);
        channel_run(&down, atx, fd, 40);
        for (int i = 0; i < 40; i++) { arx[i] = dsp_sat16(fu[i] + echo * atx[i]); crx[i] = dsp_sat16(fd[i] + echo * ctx[i]); }
        v34_process(&a.m, arx, atx, 40);
        v34_process(&c.m, crx, ctx, 40);
        if (getenv("MSEDBG") && now % 2000 == 0 && a.m.state >= V34_P3)
            printf("  %7.3f s  mse ans %.3f (mode %d agc %.4f) call %.3f (mode %d agc %.4f) ec erle %.1f / %.1f\n", now / 8000.0, (double)a.m.mse, a.m.rx_mode, (double)a.m.agc_gain,
                   (double)c.m.mse, c.m.rx_mode, (double)c.m.agc_gain, (double)ec_erle_db(&a.m.ec), (double)ec_erle_db(&c.m.ec));
        if (a.m.state == V34_FAILED || c.m.state == V34_FAILED) break;
        if (a.ngot >= (int)strlen(pc) && c.ngot >= (int)strlen(pa)) break;
    }
    bool ok_a = a.ngot >= (int)strlen(pc) && !memcmp(a.got, pc, strlen(pc));
    bool ok_c = c.ngot >= (int)strlen(pa) && !memcmp(c.got, pa, strlen(pa));
    printf("rate %d / %d, answer got %d/%d %s, caller got %d/%d %s, decoder bad frames %u / %u, mse %.3f / %.3f\n",
           a.m.rate, c.m.rate, a.ngot, (int)strlen(pc), ok_a ? "ok" : "WRONG", c.ngot, (int)strlen(pa), ok_c ? "ok" : "WRONG",
           a.m.dec.bad_frames, c.m.dec.bad_frames, (double)a.m.dec.mse, (double)c.m.dec.mse);
    if (verbose) printf("answer bits: %s\ncaller bits: %s\n", bitlog[0], bitlog[1]);
    if (verbose) { printf("answer got: %.*s\ncaller got: %.*s\n", a.ngot, a.got, c.ngot, c.got); }
    bool ok = ok_a && ok_c;
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
