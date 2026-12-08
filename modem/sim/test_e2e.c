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
#include "fake_dc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define BLK 40
#define now dc_now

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
    dc.hold_ms = 1000;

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
