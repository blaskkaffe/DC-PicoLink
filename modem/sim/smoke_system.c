/*
 * System smoke test: the whole device in simulation, with models of the
 * chosen hardware around the real code.
 *
 *  fake Dreamcast (dials, V.32bis or V.22bis caller, game-like traffic)
 *    | line: cable, 1:1 transformer high-pass, noise, clock offset vs codec XO
 *  board analog: codec DAC/ADC filters, hybrid echo (dispersive), int16 codec
 *    | firmware audio path: 5 ms blocks, TX written 120 samples ahead (as audio.c)
 *  RP2350 core 0: line_process()            <- real code
 *  RP2350 core 1: link pump, CREDIT, STATUS <- same logic as firmware main.c
 *    | UART 921600 baud, byte-accurate rate limit, real lib/link.c framing
 *  ESP32-S3: credit-limited sender (~150 ms of line time in flight), priority queue for
 *            small frames + 512-byte bulk queue (as firmware main.c),
 *            "application" = echo server + optional bulk download
 *
 * Scenarios: (1) game traffic, 60-byte packets every 100 ms, round-trip time
 * measured; (2) the same while the ESP pushes a 30 KB download (latency must
 * stay bounded, every byte must arrive in order); (3) hang up and redial;
 * (4) carrier loss mid-call (NO CARRIER, loop break, redial).
 *
 * usage: smoke_system [v32|v22] [v8]
 */
#include "../lib/linectl.h"
#include "../lib/link.h"
#include "channel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define BLK 40
#define TX_LEAD 120                 /* firmware AUDIO_TX_LEAD */
#define UART_BYTES_PER_BLK 460      /* 921600 baud, 10 bits/byte, 5 ms */
#define INFLIGHT_MS 150             /* CONFIG_DCM_INFLIGHT_MS */
#define ESP_BUF 512                 /* CONFIG_DCM_TX_BUFFER (bulk queue) */

static long now;                    /* samples */
static int pkt_len = 60;            /* game packet size */
static double secs(void) { return now / 8000.0; }

/* ------------------------------------------------------------ byte FIFO */
typedef struct { uint8_t *b; int cap, head, tail, n; } fifo_t;
static void fifo_init(fifo_t *f, int cap) { f->b = malloc((size_t)cap); f->cap = cap; f->head = f->tail = f->n = 0; }
static int fifo_put(fifo_t *f, const uint8_t *p, int n) { int k = 0; while (k < n && f->n < f->cap) { f->b[f->head] = p[k++]; f->head = (f->head + 1) % f->cap; f->n++; } return k; }
static int fifo_get(fifo_t *f, uint8_t *p, int n) { int k = 0; while (k < n && f->n > 0) { p[k++] = f->b[f->tail]; f->tail = (f->tail + 1) % f->cap; f->n--; } return k; }

/* ------------------------------------------------------------ fake Dreamcast */
typedef enum { DC_ONHOOK, DC_WAIT_DT, DC_DIAL, DC_MODEM, DC_HUNGUP } dcst_t;
typedef struct {
    dcst_t st;
    bool use32, use_v8, v8_done;
    long t;
    bool offhook;
    tonedet_t dt;
    tonegen_t gen;
    int digit, phase;
    v22_t m22; v32_t m32; v8_t v8;
    async_tx_t atx; async_rx_t arx;
    /* traffic */
    uint8_t txq[4096]; int txh, txt;
    long next_pkt;
    int seq;
    long sent_at[4096];             /* by sequence number */
    int expect_seq, expect_pos;     /* echo checking */
    double rtt_sum, rtt_max, rtt_min; int rtt_n;
    long bulk_got; uint8_t bulk_next; long bulk_bad;
    long echo_bad;
    int rate;
    bool cut;                       /* scenario 4: line cut */
} dc_t;

static bool dc_data(dc_t *d) { return d->use32 ? d->m32.state == V32_DATA : d->m22.state == V22_DATA; }
static int dc_get_byte(void *u) { dc_t *d = u; if (!dc_data(d) || d->txh == d->txt) return -1; int b = d->txq[d->txt]; d->txt = (d->txt + 1) % 4096; return b; }

/* Received byte stream: echoed game packets are 0xA5 seq_lo seq_hi + 97 payload
 * bytes; bulk download bytes are 0x00..0x7F counting (high bit never set);
 * game packet bytes all have the high bit set except the header... keep the
 * two streams apart by tagging: echo bytes |0x80, bulk bytes & 0x7F. */
static void dc_put_byte(void *u, uint8_t b)
{
    dc_t *d = u;
    if (!(b & 0x80)) {                      /* bulk download */
        if (b != d->bulk_next) d->bulk_bad++;
        d->bulk_next = (uint8_t)((b + 1) & 0x7F);
        d->bulk_got++;
        return;
    }
    /* echo of our own packets: 100 bytes, first = 0x80 | (seq & 0x7F) */
    if (d->expect_pos == 0) { d->expect_seq = b & 0x7F; }
    d->expect_pos++;
    if (d->expect_pos == pkt_len) {
        int s = d->expect_seq;
        long sent = d->sent_at[s];
        if (sent > 0) {
            double rtt = (now - sent) / 8.0;   /* ms, from first byte queued to last byte back */
            d->rtt_sum += rtt; d->rtt_n++;
            if (rtt > d->rtt_max) d->rtt_max = rtt;
            if (d->rtt_min == 0 || rtt < d->rtt_min) d->rtt_min = rtt;
            d->sent_at[s] = 0;
        }
        d->expect_pos = 0;
    }
}
static int dc_get_bit(void *u) { return async_tx_bit(&((dc_t *)u)->atx); }
static void dc_put_bit(void *u, int b) { async_rx_bit(&((dc_t *)u)->arx, b); }
static void dc_st22(void *u, v22_state_t s, int r) { if (s == V22_DATA) ((dc_t *)u)->rate = r; }
static void dc_st32(void *u, v32_state_t s, int r) { if (s == V32_DATA) ((dc_t *)u)->rate = r; }

static void dc_init(dc_t *d, bool use32, bool use_v8)
{
    memset(d, 0, sizeof(*d));
    d->use32 = use32; d->use_v8 = use_v8;
    tonedet_init(&d->dt, 425, 160);
    async_tx_init(&d->atx, dc_get_byte, d);
    async_rx_init(&d->arx, dc_put_byte, d);
    v22_config_t c22 = { .role = V22_CALL, .max_rate = 2400, .tx_dbfs = -10, .get_bit = dc_get_bit, .put_bit = dc_put_bit, .status = dc_st22, .user = d };
    v22_init(&d->m22, &c22);
    v32_config_t c32 = { .role = V32_CALL, .rates = V32_RATE_ALL, .tx_dbfs = -10, .echo_bulk = -1, .get_bit = dc_get_bit, .put_bit = dc_put_bit, .status = dc_st32, .user = d };
    v32_init(&d->m32, &c32);
    v8_config_t c8 = { .role = V8_CALL, .modulations = V8_MOD_V34 | V8_MOD_V32 | V8_MOD_V22, .tx_dbfs = -10, .lapm = true };
    v8_init(&d->v8, &c8);
}

static void dc_call(dc_t *d)       /* start (or restart) a call */
{
    d->st = DC_ONHOOK; d->t = 0; d->offhook = false; d->digit = 0; d->phase = 0; d->v8_done = false; d->rate = 0;
    d->txh = d->txt = 0; d->expect_pos = 0; d->next_pkt = 0;
    async_tx_init(&d->atx, dc_get_byte, d);
    async_rx_init(&d->arx, dc_put_byte, d);
    tonedet_init(&d->dt, 425, 160);
}

static void dc_run(dc_t *d, const int16_t *rx, int16_t *tx)
{
    d->t += BLK;
    memset(tx, 0, sizeof(int16_t) * BLK);
    switch (d->st) {
    case DC_ONHOOK:
        if (d->t >= 2400) { d->offhook = true; d->st = DC_WAIT_DT; d->t = 0; }
        break;
    case DC_WAIT_DT:
        for (int i = 0; i < BLK; i++) tonedet_sample(&d->dt, rx[i], 0.6f, 200);
        if (d->dt.hits >= 15) { d->st = DC_DIAL; d->t = 0; }
        break;
    case DC_DIAL: {
        static const char *num = "5551234";
        if (d->phase == 0) { tonegen_dtmf(&d->gen, num[d->digit], -8); d->phase = 1; d->t = 0; }
        if (d->phase == 1) { for (int i = 0; i < BLK; i++) tx[i] = dsp_sat16(tonegen_next(&d->gen)); if (d->t >= 640) { d->phase = 2; d->t = 0; } }
        else if (d->phase == 2 && d->t >= 640) {
            d->phase = 0;
            if (!num[++d->digit]) {
                d->st = DC_MODEM;
                if (d->use_v8) v8_start(&d->v8); else if (d->use32) v32_start(&d->m32); else v22_start(&d->m22);
            }
        }
        break;
    }
    case DC_MODEM:
        if (d->use_v8 && !d->v8_done) {
            v8_process(&d->v8, rx, tx, BLK);
            if (d->v8.state == V8_DONE) { d->v8_done = true; d->use32 = d->v8.selected == V8_MOD_V32; if (d->use32) v32_start(&d->m32); else v22_start(&d->m22); }
        } else if (d->use32) v32_process(&d->m32, rx, tx, BLK);
        else v22_process(&d->m22, rx, tx, BLK);
        if (d->cut) memset(tx, 0, sizeof(int16_t) * BLK);
        break;
    case DC_HUNGUP:
        break;
    }
}

/* game packet: 100 bytes, all with the high bit set */
static void dc_send_packet(dc_t *d)
{
    int s = d->seq++ & 0x7F;
    d->sent_at[s] = now;
    for (int i = 0; i < pkt_len; i++) {
        uint8_t b = (uint8_t)(0x80 | (i == 0 ? s : (i * 7 + s) & 0x7F));
        int nh = (d->txh + 1) % 4096;
        if (nh == d->txt) return;
        d->txq[d->txh] = b; d->txh = nh;
    }
}

/* ------------------------------------------------------------ ESP32-S3 model */
typedef struct {
    link_dec_t dec;
    fifo_t ppp_out;                 /* priority queue (small frames: game traffic) */
    fifo_t bulk;                    /* bulk queue (large frames: download), CONFIG_DCM_TX_BUFFER */
    uint32_t sent_total, credit_total;
    long bulk_left; uint8_t bulk_next;
    bool connected;
    int events_connect, events_nocarrier, events_onhook;
    long drops;
    int inflight_cap;
} esp_t;
static esp_t esp;
static fifo_t uart_rp2esp, uart_esp2rp;

static void esp_frame(void *u, uint8_t type, const uint8_t *p, size_t n)
{
    (void)u;
    if (type == LINK_DATA) {
        /* application: echo game bytes back (the PPP stand-in) */
        for (size_t i = 0; i < n; i++) if (p[i] & 0x80) { if (fifo_put(&esp.ppp_out, &p[i], 1) != 1) esp.drops++; }
    } else if (type == LINK_CREDIT && n >= 4) {
        esp.credit_total = (uint32_t)link_get_i32(p);
    } else if (type == LINK_EVENT && n >= 5) {
        if (p[0] == LEV_CONNECT) {
            int cap = link_get_i32(&p[1]) / 10 * INFLIGHT_MS / 1000;
            esp.inflight_cap = cap < 64 ? 64 : (cap > 512 ? 512 : cap);
            esp.connected = true; esp.events_connect++; esp.ppp_out.n = esp.ppp_out.head = esp.ppp_out.tail = 0; esp.bulk.n = esp.bulk.head = esp.bulk.tail = 0; }
        if (p[0] == LEV_NO_CARRIER) { esp.connected = false; esp.events_nocarrier++; }
        if (p[0] == LEV_ONHOOK) { esp.connected = false; esp.events_onhook++; }
    }
}

static void esp_block(void)
{
    uint8_t buf[UART_BYTES_PER_BLK];
    int k = fifo_get(&uart_rp2esp, buf, UART_BYTES_PER_BLK);          /* UART rate limit */
    link_dec_feed(&esp.dec, buf, (size_t)k, esp_frame, NULL);
    /* bulk download generator behaves like TCP: only writes when there is room */
    while (esp.connected && esp.bulk_left > 0 && esp.bulk.n < esp.bulk.cap) {
        uint8_t b = esp.bulk_next; esp.bulk_next = (uint8_t)((b + 1) & 0x7F);
        fifo_put(&esp.bulk, &b, 1); esp.bulk_left--;
    }
    /* credit-limited sender (link_tx_task) */
    uint32_t inflight = esp.sent_total - esp.credit_total;
    while ((int)inflight < esp.inflight_cap && (esp.ppp_out.n > 0 || esp.bulk.n > 0)) {
        uint8_t d[200];
        int room = esp.inflight_cap - (int)inflight; if (room > 200) room = 200;
        int n = fifo_get(&esp.ppp_out, d, room);            /* priority first */
        if (!n) n = fifo_get(&esp.bulk, d, room);
        uint8_t wire[LINK_MAX_WIRE];
        size_t w = link_encode(LINK_DATA, d, (size_t)n, wire);
        fifo_put(&uart_esp2rp, wire, (int)w);
        esp.sent_total += (uint32_t)n;
        inflight += (uint32_t)n;
    }
}

/* ------------------------------------------------------------ RP2350 core 1 model */
static line_t line;
static link_dec_t rp_dec;
static uint32_t last_credit; static long next_credit;
static spsc_t ev_q; static uint8_t ev_buf[1024];

static void on_event(void *u, line_event_t ev, int arg, const char *str)
{
    (void)u;
    size_t len = str ? strlen(str) : 0; if (len > 64) len = 64;
    if (spsc_free(&ev_q) < 6 + len) return;
    uint8_t rec[6]; rec[0] = (uint8_t)ev; link_put_i32(&rec[1], arg); rec[5] = (uint8_t)len;
    spsc_write(&ev_q, rec, 6); if (len) spsc_write(&ev_q, (const uint8_t *)str, len);
    if (ev == LEV_CONNECT) printf("    %7.2f s  CONNECT %d %s\n", secs(), arg, str ? str : "");
    if (ev == LEV_NO_CARRIER) printf("    %7.2f s  NO CARRIER\n", secs());
    if (ev == LEV_ONHOOK) printf("    %7.2f s  on-hook\n", secs());
}
static void rp_frame(void *u, uint8_t type, const uint8_t *p, size_t n)
{
    (void)u;
    if (type == LINK_DATA) line_write(&line, p, n);
}
static void rp_send(uint8_t type, const uint8_t *p, size_t n)
{
    uint8_t wire[LINK_MAX_WIRE];
    size_t w = link_encode(type, p, n, wire);
    fifo_put(&uart_rp2esp, wire, (int)w);
}
static void rp_core1_block(void)
{
    uint8_t buf[UART_BYTES_PER_BLK];
    int k = fifo_get(&uart_esp2rp, buf, UART_BYTES_PER_BLK);
    link_dec_feed(&rp_dec, buf, (size_t)k, rp_frame, NULL);
    uint8_t d[128];
    size_t n = line_read(&line, d, sizeof d);
    if (n) rp_send(LINK_DATA, d, n);
    while (spsc_used(&ev_q) >= 6) {
        uint8_t rec[70]; spsc_read(&ev_q, rec, 6); size_t len = rec[5]; if (len) spsc_read(&ev_q, rec + 6, len);
        uint8_t p[70]; p[0] = rec[0]; memcpy(&p[1], &rec[1], 4); memcpy(&p[5], &rec[6], len);
        rp_send(LINK_EVENT, p, 5 + len);
    }
    uint32_t consumed = line.to_dc.tail;
    if (consumed != last_credit && now >= next_credit) {
        uint8_t c[4]; link_put_i32(c, (int32_t)consumed); rp_send(LINK_CREDIT, c, 4);
        last_credit = consumed; next_credit = now + 160;
    }
}

/* ------------------------------------------------------------ analog models */
typedef struct { biquad_t hp1, hp2, lp1, lp2; } afe_t;
static void afe_init(afe_t *a)
{
    biquad_highpass(&a->hp1, 200, 0.707f);   /* coupling capacitor + transformer magnetising inductance */
    biquad_highpass(&a->hp2, 120, 0.6f);
    biquad_lowpass(&a->lp1, 3700, 0.707f);   /* codec reconstruction / anti-alias filters */
    biquad_lowpass(&a->lp2, 3700, 0.707f);
}
static float afe_run(afe_t *a, float x) { return biquad_run(&a->lp2, biquad_run(&a->lp1, biquad_run(&a->hp2, biquad_run(&a->hp1, x)))); }

/* ------------------------------------------------------------ main */
int main(int argc, char **argv)
{
    bool use32 = !(argc > 1 && !strcmp(argv[1], "v22"));
    bool use_v8 = argc > 2 && !strcmp(argv[2], "v8");
    static dc_t dc;
    dc_init(&dc, use32, use_v8);
    dc_call(&dc);
    fifo_init(&uart_rp2esp, 65536); fifo_init(&uart_esp2rp, 65536); fifo_init(&esp.ppp_out, 1024); fifo_init(&esp.bulk, ESP_BUF);
    link_dec_init(&esp.dec); link_dec_init(&rp_dec);
    spsc_init(&ev_q, ev_buf, sizeof ev_buf);

    line_config_t cfg; line_config_defaults(&cfg);
    cfg.event = on_event; cfg.v8_enable = use_v8;
    line_init(&line, &cfg);

    channel_t up, down;                       /* cable + line noise + clock offset (DC crystal vs codec XO) */
    long total = 8000L * 240;
    /* bulk delay must cover the interpolator lookahead (17) plus clock drift over the run */
    int cdelay = 17 + (int)(60e-6 * 8000 * (total / 8000.0)) + 24;
    channel_init(&up, 1, 50, 60, cdelay, 31);
    channel_init(&down, 1, 50, -60, cdelay, 32);
    afe_t afe_rx, afe_tx; afe_init(&afe_rx); afe_init(&afe_tx);
    static const float hyb[4] = { 0.20f, -0.08f, 0.03f, -0.01f };   /* about -14 dB, dispersive */
    static float dac_hist[8192]; long dac_pos = 0;
    static int16_t lead[TX_LEAD + BLK]; int lead_n = TX_LEAD;      /* firmware TX lead: starts with silence */
    memset(lead, 0, sizeof lead);
    float dc_echo = powf(10, -12 / 20.0f);

    int16_t fw_rx[BLK], fw_tx[BLK], dc_rx[BLK], dc_tx[BLK] = { 0 }, line_out[BLK];
    float fu[BLK], fd[BLK];

    int scenario = 1, calls_ok = 0;
    long bulk_size = 30000;
    long scen_start = 0;
    bool ok = true;
    printf("smoke test: %s caller%s\n", use32 ? "V.32bis" : "V.22bis", use_v8 ? " with V.8" : "");
    printf("  scenario 1: game traffic (60-byte packets every 100 ms, echoed; 30 every 200 ms at V.22bis)\n");
    for (now = 0; now < total; now += BLK) {
        /* board TX: firmware block goes out TX_LEAD samples later through the DAC */
        for (int i = 0; i < BLK; i++) line_out[i] = lead[i];
        memmove(lead, lead + BLK, sizeof(int16_t) * (size_t)(lead_n - BLK + BLK));
        float out_f[BLK];
        for (int i = 0; i < BLK; i++) { out_f[i] = getenv("NOAFE") ? line_out[i] : afe_run(&afe_tx, line_out[i]); dac_hist[(dac_pos + i) & 8191] = out_f[i]; }
        int16_t out16[BLK]; for (int i = 0; i < BLK; i++) out16[i] = dsp_sat16(out_f[i]);
        channel_run(&down, out16, fd, BLK);
        channel_run(&up, dc_tx, fu, BLK);
        for (int i = 0; i < BLK; i++) {
            float e = 0;
            for (int k = 0; k < 4; k++) e += hyb[k] * dac_hist[(dac_pos + i - k) & 8191];
            if (getenv("NOECHO")) e = 0;
            fw_rx[i] = dsp_sat16(getenv("NOAFE") ? fu[i] + e : afe_run(&afe_rx, fu[i] + e));
            dc_rx[i] = dsp_sat16(fd[i] + dc_echo * dc_tx[i]);
        }
        dac_pos += BLK;

        line_process(&line, fw_rx, fw_tx, BLK, dc.offhook);       /* core 0 */
        memcpy(lead + TX_LEAD, fw_tx, sizeof fw_tx);              /* written TX_LEAD ahead */
        rp_core1_block();                                          /* core 1 */
        esp_block();                                               /* ESP32-S3 */
        dc_run(&dc, dc_rx, dc_tx);                                 /* Dreamcast */

        /* traffic and scenario control */
        bool up_now = dc.st == DC_MODEM && dc_data(&dc) && line.state == LINE_DATA;
        /* game-like load: 60-byte packets every 100 ms (about 6 kbit/s with start/stop
         * bits) at V.32bis rates, 30 bytes every 200 ms at V.22bis */
        if (up_now && now >= dc.next_pkt && scenario <= 2) {
            pkt_len = dc.rate >= 7200 ? 60 : 30;
            dc_send_packet(&dc); dc.next_pkt = now + (dc.rate >= 7200 ? 800 : 1600);
        }
        if (scen_start == 0 && up_now) {
            scen_start = now;
            if (getenv("DIAG")) printf("    diag: board train_mse %.3f echo_res %.0f in_pow %.0f mse %.3f echo delay %d | DC mse %.3f train %.3f\n",
                line.v32.train_mse, line.v32.echo_res_pow, line.v32.in_pow, line.v32.d.mse, line.v32.ec_delay_measured, dc.m32.d.mse, dc.m32.train_mse);
        }
        if (getenv("DIAG") && up_now && (now % 16000) == 0) printf("    diag t=%.0f: board mse %.3f carrier %d | DC mse %.3f\n", secs(), line.v32.d.mse, line.v32.d.carrier, dc.m32.d.mse);
        if (scenario == 1 && scen_start && now - scen_start > 8000L * 20) {
            printf("    game RTT over %d packets: min %.0f / avg %.0f / max %.0f ms at %d bit/s\n",
                   dc.rtt_n, dc.rtt_min, dc.rtt_n ? dc.rtt_sum / dc.rtt_n : 0, dc.rtt_max, dc.rate);
            bool s1 = dc.rtt_n >= (dc.rate >= 7200 ? 180 : 90) && dc.rtt_max < (dc.rate >= 9600 ? 400 : 1500);
            printf("    scenario 1: %s\n", s1 ? "PASS" : "FAIL"); ok &= s1;
            printf("  scenario 2: download (30 KB, 6 KB at V.22bis) while the game keeps sending\n");
            scenario = 2; scen_start = now; dc.rtt_n = 0; dc.rtt_sum = dc.rtt_max = dc.rtt_min = 0;
            bulk_size = dc.rate >= 7200 ? 30000 : 6000;      /* 2400 bit/s shared with the game: keep it short */
            esp.bulk_left = bulk_size; esp.bulk_next = 0; dc.bulk_got = 0; dc.bulk_next = 0; dc.bulk_bad = 0;
        }
        if (scenario == 2 && esp.bulk_left == 0 && dc.bulk_got >= bulk_size) {
            double t = (now - scen_start) / 8000.0;
            printf("    download: %ld bytes in %.1f s (%.0f bit/s of payload), %ld out of order, game RTT avg %.0f / max %.0f ms\n",
                   dc.bulk_got, t, dc.bulk_got * 10 / t, dc.bulk_bad, dc.rtt_n ? dc.rtt_sum / dc.rtt_n : 0, dc.rtt_max);
            bool s2 = dc.bulk_bad == 0 && esp.drops == 0 && dc.rtt_max < (dc.rate >= 9600 ? 1200 : 4000);
            printf("    scenario 2: %s (ESP drops %ld, line FIFO overruns %u)\n", s2 ? "PASS" : "FAIL", esp.drops, (unsigned)line.overruns);
            ok &= s2;
            printf("  scenario 3: hang up and redial (3 calls)\n");
            scenario = 3; calls_ok = 1;
            dc.offhook = false; dc.st = DC_HUNGUP; dc.t = 0;
        }
        if (scenario == 3 && dc.st == DC_HUNGUP && dc.t > 8000) { dc_call(&dc); scen_start = 0; }
        if (scenario == 3 && up_now && scen_start && now - scen_start > 8000L * 3) {
            calls_ok++;
            if (calls_ok >= 3) {
                printf("    scenario 3: PASS (%d calls connected)\n", calls_ok);
                printf("  scenario 4: line cut mid-call for 4 s\n");
                scenario = 4; dc.cut = true; scen_start = now;
            } else { dc.offhook = false; dc.st = DC_HUNGUP; dc.t = 0; }
        }
        if (scenario == 4 && dc.cut && now - scen_start > 8000L * 4) {
            /* the Dreamcast notices too and hangs up; then redials */
            dc.cut = false; dc.offhook = false; dc.st = DC_HUNGUP; dc.t = 0;
        }
        if (scenario == 4 && !dc.cut && dc.st == DC_HUNGUP && dc.t > 8000) { dc_call(&dc); scen_start = 0; scenario = 5; }
        if (scenario == 5 && up_now && scen_start && now - scen_start > 8000L * 2) {
            bool s4 = esp.events_nocarrier >= 1;
            printf("    scenario 4: %s (NO CARRIER reported %d time(s), reconnected after the cut)\n", s4 ? "PASS" : "FAIL", esp.events_nocarrier);
            ok &= s4;
            scenario = 6;
            break;
        }
    }
    if (scenario < 6) { printf("  stopped in scenario %d at %.1f s: FAIL\n", scenario, secs()); ok = false; }
    printf("  link: %d CONNECT events, %d NO CARRIER, %d on-hook; link CRC errors %u/%u\n",
           esp.events_connect, esp.events_nocarrier, esp.events_onhook, (unsigned)esp.dec.crc_errors, (unsigned)rp_dec.crc_errors);
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
