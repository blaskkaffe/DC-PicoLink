/*
 * V.32bis modem-to-modem simulation: answer modem <-> call modem over a line model.
 * usage: test_v32 [snr_db] [ppm] [echo_db] [rate_ans] [rate_call] [seconds] [atten_db] [seed] [echo_delay]
 * rate_* is the highest rate offered (4800..14400)
 * Exit code 0 when both ends connect and data errors are within limits.
 */
#include "../lib/v32bis.h"
#include "../lib/async.h"
#include "channel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define BLK 40

typedef struct {
    const char *name;
    v32_t m;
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

long now;

static int get_byte(void *u)
{
    end_t *e = u;
    if (e->m.state != V32_DATA) return -1;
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

static void status(void *u, v32_state_t s, int rate)
{
    end_t *e = u;
    printf("  %7.3f s  %-6s -> %s%s", now / 8000.0, e->name, v32_state_name(s), rate ? "" : "\n");
    if (rate) {
        printf(" %d bit/s\n", rate);
        e->connected_rate = rate;
        e->connect_sample = now;
    }
}

static int rates_upto(int r)
{
    int m = V32_RATE_4800;
    if (r >= 7200) m |= V32_RATE_7200;
    if (r >= 9600) m |= V32_RATE_9600;
    if (r >= 12000) m |= V32_RATE_12000;
    if (r >= 14400) m |= V32_RATE_14400;
    return m;
}

static int echo_delay_cfg = 0;

static void end_init(end_t *e, const char *name, v32_role_t role, int max_rate, uint32_t seed)
{
    memset(e, 0, sizeof(*e));
    e->name = name;
    e->tx_rng = seed;
    async_tx_init(&e->atx, get_byte, e);
    async_rx_init(&e->arx, put_byte, e);
    v32_config_t c = {
        .role = role, .rates = rates_upto(max_rate), .tx_dbfs = -10.0f, .echo_bulk = echo_delay_cfg,
        .get_bit = async_tx_bit, .put_bit = async_rx_bit, .status = status,
    };
    c.user = e;
    v32_init(&e->m, &c);
    /* async framing callbacks need their own user pointers */
    e->m.cfg.user = e;
}

/* glue: the modem calls get_bit(user=end) -> async */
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
    int rate_a = argc > 4 ? atoi(argv[4]) : 14400;
    int rate_c = argc > 5 ? atoi(argv[5]) : 14400;
    float secs = argc > 6 ? atof(argv[6]) : 20;
    float atten = argc > 7 ? atof(argv[7]) : 6;
    uint32_t seed = argc > 8 ? (uint32_t)atoi(argv[8]) : 1;
    int echo_delay = argc > 9 ? atoi(argv[9]) : 160;   /* audio-path delay of our own echo, samples */
    if (echo_delay < BLK) echo_delay = BLK;            /* the current block's samples are not known yet */
    echo_delay_cfg = argc > 10 ? atoi(argv[10]) : -1;   /* -1: modems measure it */

    static end_t a, c;
    end_init(&a, "answer", V32_ANSWER, rate_a, 1234);
    end_init(&c, "call", V32_CALL, rate_c, 98765);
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

    printf("snr %.0f dB, clock offset %.0f ppm, echo %.0f dB (delay %d), atten %.0f dB, rates %d/%d\n",
           snr, ppm, echo_db, echo_delay, atten, rate_a, rate_c);
    v32_start(&c.m);
    v32_start(&a.m);

    int16_t a_tx[BLK] = { 0 }, c_tx[BLK] = { 0 }, a_rx[BLK], c_rx[BLK];
    static float a_hist[8192], c_hist[8192];   /* our own transmit history, for delayed echo */
    long hpos = 0;
    float fa[BLK], fc[BLK];
    long total = (long)(secs * 8000);
    for (now = 0; now < total; now += BLK) {
        channel_run(&a2c, a_tx, fc, BLK);
        channel_run(&c2a, c_tx, fa, BLK);
        /* Echo of what each modem sent echo_delay samples ago, through a slightly
         * dispersive hybrid (3-tap response) so the canceller has real work to do. */
        static const float hy[3] = { 1.0f, -0.35f, 0.12f };
        for (int i = 0; i < BLK; i++) {
            long j = hpos + i - echo_delay;
            float ea = 0, ec = 0;
            for (int k = 0; k < 3; k++) {
                long jj = j - k;
                if (jj >= 0) { ea += hy[k] * a_hist[jj & 8191]; ec += hy[k] * c_hist[jj & 8191]; }
            }
            a_rx[i] = dsp_sat16(fa[i] + echo_gain * ea);
            c_rx[i] = dsp_sat16(fc[i] + echo_gain * ec);
        }
        v32_process(&a.m, a_rx, a_tx, BLK);
        v32_process(&c.m, c_rx, c_tx, BLK);
        for (int i = 0; i < BLK; i++) { a_hist[(hpos + i) & 8191] = a_tx[i]; c_hist[(hpos + i) & 8191] = c_tx[i]; }
        hpos += BLK;
        if (now % 8000 == 0 && getenv("TRACE")) {
            v32_dsp_t *d = &a.m.d;
            float cn = 0, cd = 1e-9f;
            for (int i = 0; i < V32_EQ_TAPS; i++) { float w = cf_pow(d->eq[i]); cn += w * i; cd += w; }
            printf("  t=%2lds A mse %.3f ti %+.5f centroid %5.2f eqnorm %.2f dth %+.5f | C mse %.3f ti %+.5f\n",
                   now / 8000, d->mse, d->timing_int, cn / cd, sqrtf(cd), d->dtheta, c.m.d.mse, c.m.d.timing_int);
        }
    }

    long n1, n2;
    long e1 = compare(&a, &c, &n1), e2 = compare(&c, &a, &n2);
    printf("bytes a tx %ld rx %ld, c tx %ld rx %ld; rx modes a %d c %d, e_seen a %d c %d\n", a.tx_bytes, a.rx_bytes, c.tx_bytes, c.rx_bytes, a.m.d.rx_mode, c.m.d.rx_mode, a.m.d.e_seen, c.m.d.e_seen);
    printf("c got: "); for (int i = 0; i < 16 && i < c.rx_bytes; i++) printf("%02x ", c.got[i]); printf("\na sent: "); for (int i = 0; i < 16; i++) printf("%02x ", a.sent[i]); printf("\n");
    printf("answer->call: %ld/%ld byte errors   call->answer: %ld/%ld byte errors\n", e1, n1, e2, n2);
    printf("answer rx mse %.3f, call rx mse %.3f, ERLE answer %.1f dB call %.1f dB, echo delay measured %d/%d\n",
           a.m.d.mse, c.m.d.mse, ec_erle_db(&a.m.d.ec), ec_erle_db(&c.m.d.ec), a.m.ec_delay_measured, c.m.ec_delay_measured);
    /* The modems may pick a lower rate than offered on a poor line; that is
     * correct behaviour. Pass = both ends agree on a rate and data is clean. */
    int offered = rate_a < rate_c ? rate_a : rate_c;
    bool ok = a.connected_rate > 0 && a.connected_rate == c.connected_rate && a.connected_rate <= offered &&
              n1 > 100 && n2 > 100 && e1 <= n1 / 1000 && e2 <= n2 / 1000;
    printf("rate %d (offered %d)\n", a.connected_rate, offered);
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
