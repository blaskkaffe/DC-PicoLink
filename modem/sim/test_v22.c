/*
 * V.22bis modem-to-modem simulation: answer modem <-> call modem over a line model.
 * usage: test_v22 [snr_db] [ppm] [echo_db] [max_rate_ans] [max_rate_call] [seconds] [atten_db]
 * Exit code 0 when both ends connect and data errors are within limits.
 */
#include "../lib/v22bis.h"
#include "../lib/async.h"
#include "channel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define BLK 40

typedef struct {
    const char *name;
    v22_t m;
    async_tx_t atx;
    async_rx_t arx;
    uint32_t tx_rng;
    long tx_bytes, rx_bytes;
    uint8_t sent[1 << 16];
    uint8_t got[1 << 16];
    long t;
    int connected_rate;
    long connect_sample;
} end_t;

long now; long dbg_now;

static int get_byte(void *u)
{
    end_t *e = u;
    if (e->m.state != V22_DATA) return -1;
    if (e->tx_bytes >= (long)sizeof(e->sent)) return -1;
    e->tx_rng = e->tx_rng * 1103515245u + 12345u;
    uint8_t b = (uint8_t)(e->tx_rng >> 16);
    e->sent[e->tx_bytes++] = b;
    return b;
}

static void put_byte(void *u, uint8_t b)
{
    end_t *e = u;
    if (e->rx_bytes < (long)sizeof(e->got)) e->got[e->rx_bytes] = b;
    e->rx_bytes++;
}

static void status(void *u, v22_state_t s, int rate)
{
    end_t *e = u;
    printf("  %7.3f s  %-6s -> %s%s", now / 8000.0, e->name, v22_state_name(s), rate ? "" : "\n");
    if (rate) {
        printf(" %d bit/s\n", rate);
        e->connected_rate = rate;
        e->connect_sample = now;
    }
}

static void end_init(end_t *e, const char *name, v22_role_t role, int max_rate, uint32_t seed)
{
    memset(e, 0, sizeof(*e));
    e->name = name;
    e->tx_rng = seed;
    async_tx_init(&e->atx, get_byte, e);
    async_rx_init(&e->arx, put_byte, e);
    v22_config_t c = {
        .role = role, .max_rate = max_rate, .tx_dbfs = -10.0f, .ans_tone_ms = 3300,
        .get_bit = async_tx_bit, .put_bit = async_rx_bit, .status = status,
    };
    c.user = e;
    v22_init(&e->m, &c);
    /* async framing callbacks need their own user pointers */
    e->m.cfg.user = e;
}

/* glue: v22 calls get_bit(user=end) -> async */
static int glue_get_bit(void *u) { return async_tx_bit(&((end_t *)u)->atx); }
static void glue_put_bit(void *u, int b) { async_rx_bit(&((end_t *)u)->arx, b); }

static long compare(end_t *from, end_t *to, long *n_out)
{
    /* The receiver may have started delivering a little before or after the
     * sender's first byte (start-up garbage, or bytes sent before the far
     * receiver was ready). Find the best alignment in both directions. */
    long best_err = -1, best_n = 0;
    for (int skip_rx = 0; skip_rx < 64; skip_rx++) {
        for (int off = 0; off < 512 && off < from->tx_bytes; off++) {
            long n = to->rx_bytes - skip_rx < from->tx_bytes - off ? to->rx_bytes - skip_rx : from->tx_bytes - off;
            if (n > (long)sizeof(to->got) - skip_rx) n = sizeof(to->got) - skip_rx;
            n -= 4;                                        /* last bytes may be in flight */
            if (n < 100) continue;
            /* quick reject on the first 32 bytes */
            int quick = 0;
            for (int i = 0; i < 32; i++) quick += from->sent[i + off] != to->got[i + skip_rx];
            if (quick > 4) continue;
            long err = 0;
            for (long i = 0; i < n; i++) if (from->sent[i + off] != to->got[i + skip_rx]) err++;
            if (best_err < 0 || err < best_err) { best_err = err; best_n = n; }
        }
    }
    *n_out = best_n;
    return best_err;
}

int main(int argc, char **argv)
{
    float snr = argc > 1 ? atof(argv[1]) : 40;
    float ppm = argc > 2 ? atof(argv[2]) : 50;
    float echo_db = argc > 3 ? atof(argv[3]) : -12;
    int rate_a = argc > 4 ? atoi(argv[4]) : 2400;
    int rate_c = argc > 5 ? atoi(argv[5]) : 2400;
    float secs = argc > 6 ? atof(argv[6]) : 20;
    float atten = argc > 7 ? atof(argv[7]) : 6;
    uint32_t seed = argc > 8 ? (uint32_t)atoi(argv[8]) : 1;

    static end_t a, c;
    end_init(&a, "answer", V22_ANSWER, rate_a, 1234);
    end_init(&c, "call", V22_CALL, rate_c, 98765);
    a.m.cfg.get_bit = glue_get_bit; a.m.cfg.put_bit = glue_put_bit;
    c.m.cfg.get_bit = glue_get_bit; c.m.cfg.put_bit = glue_put_bit;

    channel_t a2c, c2a;
    /* With a clock offset the receiver reads the channel slightly faster or
     * slower than it is written. Give it enough bulk delay that the read
     * position never overtakes the write position during the run. */
    int delay = 40 + (int)ceilf(fabsf(ppm) * 1e-6f * 8000.0f * secs) + 8;
    channel_init(&a2c, atten, snr, ppm, delay, 111 * seed);
    channel_init(&c2a, atten, snr, -ppm, delay, 222 * seed);
    float echo_gain = powf(10.0f, echo_db / 20.0f);

    printf("snr %.0f dB, clock offset %.0f ppm, echo %.0f dB, atten %.0f dB, rates %d/%d\n",
           snr, ppm, echo_db, atten, rate_a, rate_c);
    v22_start(&c.m);
    v22_start(&a.m);

    int16_t a_tx[BLK] = { 0 }, c_tx[BLK] = { 0 }, a_rx[BLK], c_rx[BLK];
    float fa[BLK], fc[BLK];
    long total = (long)(secs * 8000);
    for (now = 0; now < total; now += BLK) {
        channel_run(&a2c, a_tx, fc, BLK);
        channel_run(&c2a, c_tx, fa, BLK);
        for (int i = 0; i < BLK; i++) {
            a_rx[i] = dsp_sat16(fa[i] + echo_gain * a_tx[i]);
            c_rx[i] = dsp_sat16(fc[i] + echo_gain * c_tx[i]);
        }
        dbg_now = now;
        v22_process(&a.m, a_rx, a_tx, BLK);
        v22_process(&c.m, c_rx, c_tx, BLK);
    }

    long n1, n2;
    long e1 = compare(&a, &c, &n1), e2 = compare(&c, &a, &n2);
    printf("bytes a tx %ld rx %ld, c tx %ld rx %ld\n", a.tx_bytes, a.rx_bytes, c.tx_bytes, c.rx_bytes);
    printf("answer->call: %ld/%ld byte errors   call->answer: %ld/%ld byte errors\n", e1, n1, e2, n2);
    printf("answer rx mse %.3f, call rx mse %.3f\n", a.m.rx.mse, c.m.rx.mse);
    int expect = (rate_a < rate_c ? rate_a : rate_c);
    bool ok = a.connected_rate == expect && c.connected_rate == expect && n1 > 100 && n2 > 100 &&
              e1 <= n1 / 1000 && e2 <= n2 / 1000;
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
