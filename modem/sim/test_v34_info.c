/* V.34 Phase 2 INFO layer test:
 *  1. CRC: identical to spandsp's crc_itu16 routines (oracle, compiled only into this test)
 *  2. INFO0 / INFO1c / INFO1a build -> parse round trip
 *  3. full-duplex DPSK exchange (answer 2400 Hz, call 1200 Hz) over the line model with echo
 * usage: test_v34_info [snr_db] [echo_db] [ppm] */
#include "../lib/v34_info.h"
#include "channel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifdef WITH_SPANDSP_ORACLE
uint16_t crc_itu16_calc(const uint8_t *buf, int len, uint16_t crc);
uint16_t crc_itu16_bits(uint8_t buf, int len, uint16_t crc);
/* spandsp v34tx.c crc_bit_block(), applied to a packed LSB-first buffer */
static uint16_t oracle_crc(const uint8_t *buf, int first_bit, int last_bit, uint16_t crc)
{
    int pre, post;
    last_bit++;
    pre = first_bit & 7; first_bit >>= 3;
    if (pre) { crc = crc_itu16_bits(buf[first_bit] >> pre, 8 - pre, crc); first_bit++; }
    post = last_bit & 7; last_bit >>= 3;
    if (last_bit - first_bit) crc = crc_itu16_calc(buf + first_bit, last_bit - first_bit, crc);
    if (post) crc = crc_itu16_bits(buf[last_bit], post, crc);
    return crc;
}
#endif

typedef struct { uint8_t bits[V34_INFO_MAX_BITS]; int n, pos; } src_t;
static int src_bit(void *u) { src_t *s = u; int b = s->bits[s->pos]; if (++s->pos >= s->n) s->pos = 0; return b; }

typedef struct { v34_info_rx_t rx; int frames; v34_info0_t i0; v34_info1c_t i1c; v34_info1a_t i1a; } sink_t;
static void sink_bit(void *u, int bit)
{
    sink_t *k = u;
    if (v34_info_rx_bit(&k->rx, bit)) {
        k->frames++;
        if (k->rx.expect == V34_INFO0) v34_info0_parse(k->rx.bits, &k->i0);
        else if (k->rx.expect == V34_INFO1C) v34_info1c_parse(k->rx.bits, &k->i1c);
        else v34_info1a_parse(k->rx.bits, &k->i1a);
    }
}

int main(int argc, char **argv)
{
    float snr = argc > 1 ? atof(argv[1]) : 30, echo_db = argc > 2 ? atof(argv[2]) : -10, ppm = argc > 3 ? atof(argv[3]) : 100;
    int fails = 0;
    srand(3);
#ifdef WITH_SPANDSP_ORACLE
    int bad = 0;
    for (int it = 0; it < 5000; it++) {
        uint8_t bits[128], packed[16] = { 0 };
        int n = 20 + rand() % 100;
        for (int i = 0; i < n; i++) { bits[i] = rand() & 1; packed[i >> 3] |= (uint8_t)(bits[i] << (i & 7)); }
        int first = rand() % 13, last = n - 1;
        if (v34_info_crc(bits, first, last) != oracle_crc(packed, first, last, 0xFFFF)) bad++;
    }
    printf("CRC vs spandsp: %s (%d mismatches in 5000)\n", bad ? "FAIL" : "PASS", bad);
    fails += bad != 0;
#endif
    /* round trip */
    v34_info0_t a0 = { .r2743 = 1, .r2800 = 1, .r3429 = 1, .r3000_low = 1, .r3000_high = 1, .r3200_low = 1, .r3200_high = 1,
                       .allow_3429 = 1, .power_reduction = 1, .max_rate_diff = 2, .c1664 = 1 }, b0;
    v34_info1c_t c1 = { .power_red = 2, .add_power_red = 3, .md = 0, .freq_offset = -37 }, c1b;
    for (int i = 0; i < 6; i++) { c1.rate[i].high_carrier = i & 1; c1.rate[i].preemph = i + 3; c1.rate[i].max_rate = 14 - i; }
    v34_info1a_t a1 = { .power_red = 1, .add_power_red = 4, .md = 5, .high_carrier = 1, .preemph = 6, .max_rate = 13,
                        .rate_a_to_c = 4, .rate_c_to_a = 3, .freq_offset = 12 }, a1b;
    uint8_t bits[V34_INFO_MAX_BITS];
    int n0 = v34_info0_build(&a0, bits); v34_info0_parse(bits, &b0);
    int okrt = n0 == 49 && !memcmp(&a0, &b0, sizeof a0);
    int n1 = v34_info1c_build(&c1, bits); v34_info1c_parse(bits, &c1b);
    okrt &= n1 == 109 && !memcmp(&c1, &c1b, sizeof c1);
    int n2 = v34_info1a_build(&a1, bits); v34_info1a_parse(bits, &a1b);
    okrt &= n2 == 70 && !memcmp(&a1, &a1b, sizeof a1);
    printf("build/parse round trip (49/109/70 bits): %s\n", okrt ? "PASS" : "FAIL");
    fails += !okrt;

    /* full-duplex exchange: answer sends INFO0a then INFO1a, caller sends INFO0c then INFO1c */
    for (int stage = 0; stage < 2; stage++) {
        static src_t sa, sc;
        static sink_t ka, kc;              /* ka: what the answerer receives (from the caller) */
        memset(&sa, 0, sizeof sa); memset(&sc, 0, sizeof sc); memset(&ka, 0, sizeof ka); memset(&kc, 0, sizeof kc);
        v34_info0_t c0 = a0; c0.r3429 = 0; c0.max_rate_diff = 1;
        if (stage == 0) { sa.n = v34_info0_build(&a0, sa.bits); sc.n = v34_info0_build(&c0, sc.bits);
                          v34_info_rx_init(&ka.rx, V34_INFO0); v34_info_rx_init(&kc.rx, V34_INFO0); }
        else { sa.n = v34_info1a_build(&a1, sa.bits); sc.n = v34_info1c_build(&c1, sc.bits);
               v34_info_rx_init(&ka.rx, V34_INFO1C); v34_info_rx_init(&kc.rx, V34_INFO1A); }
        dpsk_tx_t ta, tc; dpsk_rx_t ra, rc;
        dpsk_tx_init(&ta, 2400, -12, src_bit, &sa); dpsk_tx_init(&tc, 1200, -12, src_bit, &sc);
        dpsk_rx_init(&ra, 1200, sink_bit, &ka); dpsk_rx_init(&rc, 2400, sink_bit, &kc);
        channel_t up, down;
        channel_init(&up, 3, snr, ppm, 120, 11 + stage); channel_init(&down, 3, snr, -ppm, 120, 21 + stage);
        float eg = powf(10, echo_db / 20);
        int16_t xa[40], xc[40]; float fu[40], fd[40];
        for (long t = 0; t < 8000L * 4; t += 40) {
            for (int i = 0; i < 40; i++) { xa[i] = dsp_sat16(dpsk_tx_sample(&ta)); xc[i] = dsp_sat16(dpsk_tx_sample(&tc)); }
            channel_run(&up, xc, fu, 40); channel_run(&down, xa, fd, 40);
            for (int i = 0; i < 40; i++) { dpsk_rx_sample(&ra, fu[i] + eg * xa[i]); dpsk_rx_sample(&rc, fd[i] + eg * xc[i]); }
        }
        bool ok;
        if (stage == 0) ok = ka.frames >= 5 && kc.frames >= 5 && !memcmp(&ka.i0, &c0, sizeof c0) && !memcmp(&kc.i0, &a0, sizeof a0);
        else ok = ka.frames >= 5 && kc.frames >= 5 && !memcmp(&ka.i1c, &c1, sizeof c1) && !memcmp(&kc.i1a, &a1, sizeof a1);
        printf("%s exchange over the line (%.0f dB SNR, echo %.0f dB, %.0f ppm): answer got %d, caller got %d frames, crc errors %u/%u: %s\n",
               stage ? "INFO1c/INFO1a" : "INFO0a/INFO0c", snr, echo_db, ppm, ka.frames, kc.frames,
               (unsigned)ka.rx.crc_errors, (unsigned)kc.rx.crc_errors, ok ? "PASS" : "FAIL");
        fails += !ok;
    }
    printf("%s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
