/*
 * Virtual bench: the line test's hardware, simulated in real time, on two serial ports (ptys).
 *
 *   soft modem port  - the USB modem build's AT layer, line controller and PWM/ADC front end
 *   reference port   - a small Hayes modem around the fake Dreamcast's modem (the calling side)
 *
 * Both are wired through the minimal circuit's line model (sim/line_model.c), so
 * tools/linetest.py can be run against it unchanged before the real modems are at hand:
 *
 *   build/virtual_bench &            prints the two port names
 *   python3 tools/linetest.py --dut <soft> --ref <ref> --to "V.32bis 14400"
 *
 * The reference side understands what linetest.py sends it: ATZ, AT&F, ATE/V/Q/W/X/\N/%C/S,
 * AT+MS=<V22|V22B|V32|V32B|V34>,..., ATDT<digits> (DTMF, blind), ATH, +++ with guard times.
 *
 * usage: virtual_bench [snr_db] [ppm]
 */
#define _GNU_SOURCE
#include "../lib/atmodem.h"
#include "line_model.h"
#include "fake_dc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <termios.h>
#include <time.h>
#include <ctype.h>
#include <errno.h>

#define BLK LM_BLK
#define now dc_now

static int open_pty(char *name, size_t cap)
{
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0 || grantpt(m) || unlockpt(m)) { perror("pty"); exit(1); }
    snprintf(name, cap, "%s", ptsname(m));
    int s = open(name, O_RDWR | O_NOCTTY);        /* kept open: the port stays up between runs */
    struct termios t;
    tcgetattr(s, &t); cfmakeraw(&t); tcsetattr(s, TCSANOW, &t);
    fcntl(m, F_SETFL, O_NONBLOCK);
    return m;
}

static int dut_fd, ref_fd;
static uint32_t ms_now(void) { return (uint32_t)(now / 8); }

/* ---- soft modem side ---- */
static atm_t at;
static line_t line;
static void dut_write(void *u, const uint8_t *p, size_t n) { (void)u; if (write(dut_fd, p, n) < 0) { } }
static void on_event(void *u, line_event_t ev, int arg, const char *str)
{
    (void)u;
    if (ev == LEV_STATE || ev == LEV_CONNECT || ev == LEV_NO_CARRIER || ev == LEV_DIGIT)
        fprintf(stderr, "  %8.3f [soft] %s %s\n", now / 8000.0,
                ev == LEV_DIGIT ? "digit" : ev == LEV_CONNECT ? "CONNECT" : ev == LEV_NO_CARRIER ? "NO CARRIER" : "",
                ev == LEV_DIGIT ? (char[]){ (char)arg, 0 } : str ? str : "");
    if (ev == LEV_NO_CARRIER) fprintf(stderr, "  %8.3f [soft] overruns so far: %u\n", now / 8000.0, (unsigned)line.overruns);
    atm_line_event(&at, ev, arg, str);
}

/* ---- reference modem: Hayes command layer around the fake Dreamcast ---- */
static dc_t dc;
static char rline[128];
static int rn;
static enum { R_CMD, R_DIALING, R_DATA } rmode;
static uint8_t r_tx[8192];                /* host -> line */
static int r_txn;
static uint32_t r_last, r_plus_at;
static int r_plus;
static bool r_verbose = true;
static int ms_mod = 32, ms_v32 = V32_RATE_ALL, ms_v22 = 2400, ms_v34_lo = 2400, ms_v34_hi = 33600;
static uint32_t dial_at;

static void rsay(const char *s)
{
    char b[160];
    int n = snprintf(b, sizeof b, "\r\n%s\r\n", s);
    if (write(ref_fd, b, n) < 0) { }
}
static int rsrc(void *u)
{
    (void)u;
    if (!r_txn) return -1;
    int b = r_tx[0];
    memmove(r_tx, r_tx + 1, --r_txn);
    return b;
}
static void rsink(void *u, uint8_t b) { (void)u; if (rmode == R_DATA && write(ref_fd, &b, 1) < 0) { } }

static void ref_command(char *c)
{
    for (char *p = c; *p; p++) *p = (char)toupper((unsigned char)*p);
    char *a = strstr(c, "AT");
    if (!a) return;
    a += 2;
    fprintf(stderr, "  %8.3f [ref ] AT%s\n", now / 8000.0, a);
    if (!strncmp(a, "+MS=", 4)) {
        char car[8] = { 0 };
        int lo = 0, hi = 0, autom = 1;
        sscanf(a + 4, "%7[^,],%d,%d,%d", car, &autom, &lo, &hi);
        static const int r[] = { 4800, 7200, 9600, 12000, 14400 };
        static const int mk[] = { V32_RATE_4800, V32_RATE_7200, V32_RATE_9600, V32_RATE_12000, V32_RATE_14400 };
        if (!strcmp(car, "V34")) { ms_mod = 34; ms_v34_lo = lo ? lo : 2400; ms_v34_hi = hi ? hi : 33600; }
        else if (!strcmp(car, "V22")) { ms_mod = 22; ms_v22 = 1200; }
        else if (!strcmp(car, "V22B")) { ms_mod = 22; ms_v22 = 2400; }
        else if (!strncmp(car, "V32", 3)) {
            ms_mod = 32; ms_v32 = 0;
            for (int i = 0; i < 5; i++) if ((!lo || r[i] >= lo) && (!hi || r[i] <= hi)) ms_v32 |= mk[i];
        } else { rsay("ERROR"); return; }
        rsay("OK");
        return;
    }
    char *d = strchr(a, 'D');
    if (d && (d[1] == 'T' || d[1] == 'P' || isdigit((unsigned char)d[1]))) {
        dc_configure(&dc, ms_mod == 32, ms_v32, ms_v22);
        if (ms_mod == 34) dc_configure_v34(&dc, ms_v34_lo, ms_v34_hi);
        static char num[32];
        int k = 0;
        for (char *p = d + 1; *p && k < 31; p++) if (isdigit((unsigned char)*p) || *p == '*' || *p == '#') num[k++] = *p;
        num[k] = 0;
        dc.number = num;
        dc.go = true;
        rmode = R_DIALING;
        dial_at = ms_now();
        return;
    }
    if (strchr(a, 'H') && rmode != R_DIALING) { dc_hangup(&dc); }
    if (strstr(a, "V0")) r_verbose = false;
    if (strstr(a, "V1")) r_verbose = true;
    if (strchr(a, 'Z') || strstr(a, "&F")) { ms_mod = 32; ms_v32 = V32_RATE_ALL; ms_v22 = 2400; dc_hangup(&dc); }
    if (!strcmp(a, "I3") || !strcmp(a, "+GMM")) { rsay("virtual reference modem (fake Dreamcast's V.34/V.32bis/V.22bis)"); }
    rsay("OK");
}

static void ref_input(const uint8_t *p, int n)
{
    for (int i = 0; i < n; i++) {
        uint8_t b = p[i];
        if (rmode == R_DATA) {
            if (b == '+' && (r_plus ? ms_now() - r_plus_at < 1000 : ms_now() - r_last >= 1000)) { r_plus++; r_plus_at = ms_now(); }
            else r_plus = 0;
            if (r_txn < (int)sizeof r_tx) r_tx[r_txn++] = b;
            r_last = ms_now();
            continue;
        }
        if (rmode == R_DIALING) { dc_hangup(&dc); rmode = R_CMD; rsay("NO CARRIER"); continue; }   /* a key aborts */
        if (b == '\r') { rline[rn] = 0; rn = 0; ref_command(rline); }
        else if (b != '\n' && rn < (int)sizeof rline - 1) rline[rn++] = (char)b;
    }
}

int main(int argc, char **argv)
{
    float snr = argc > 1 ? (float)atof(argv[1]) : 40;
    float ppm = argc > 2 ? (float)atof(argv[2]) : 50;
    char dn[64], rnm[64];
    dut_fd = open_pty(dn, sizeof dn);
    ref_fd = open_pty(rnm, sizeof rnm);
    printf("soft modem: %s\nreference:  %s\n", dn, rnm);
    fflush(stdout);

    line_config_t cfg;
    line_config_defaults(&cfg);
    cfg.host_control = true;
    cfg.tx_dbfs = -6.0f;
    cfg.event = on_event;
    line_init(&line, &cfg);
    atm_io_t io = { .write = dut_write };
    atm_init(&at, &line, &io, "virtual soft modem (simulated RP2350)");

    dc_init(&dc, 0, true, false);
    dc.manual_start = true;
    dc.blind_dial = true;
    dc.quiet = false;
    dc.src = rsrc;
    dc.sink = rsink;
    tonedet_init(&dc.dt, 440.0f, 160);
    dc.dt_ratio = 0.3f;

    static line_model_t lm;
    lm_init(&lm, snr, ppm);
    long lm_since = 0;
    int16_t l_tx[BLK] = { 0 }, l_rx[BLK], d_tx[BLK] = { 0 }, d_rx[BLK];
    uint8_t pend[512];
    int pn = 0, po = 0;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (now = 0;; now += BLK) {
        /* host input */
        if (pn == 0) { int k = (int)read(dut_fd, pend, sizeof pend); if (k > 0) { pn = k; po = 0; } }
        if (pn) { size_t k = atm_host_input(&at, pend + po, (size_t)pn, ms_now()); po += (int)k; pn -= (int)k; }
        uint8_t rb[512];
        int k = (int)read(ref_fd, rb, sizeof rb);
        if (k > 0) ref_input(rb, k);

        /* the channel model's clock offset drifts without end: start it afresh between calls
         * (two free-running clocks for hours would need an endless buffer) */
        if (!dc.offhook && line.state == LINE_ONHOOK && now - lm_since > 8000L * 60) {
            line_model_t keep = lm;
            lm_init(&lm, snr, ppm);
            lm.pm = keep.pm; lm.ad = keep.ad; lm.rc1 = keep.rc1; lm.rc2 = keep.rc2; lm.hp = keep.hp;
            lm_since = now;
        }
        lm_run(&lm, l_tx, d_tx, l_rx, d_rx);
        line_process(&line, l_rx, l_tx, BLK, dc.offhook);
        dc_run(&dc, d_rx, d_tx, BLK);
        for (int ms = 0; ms < BLK / 8; ms++) atm_poll(&at, ms_now() + (uint32_t)ms);

        /* reference modem state */
        if (rmode == R_DIALING && dc.connected_rate) {
            char b[32];
            snprintf(b, sizeof b, "CONNECT %d", dc.connected_rate);
            rsay(b);
            rmode = R_DATA;
            r_last = ms_now();
        } else if (rmode == R_DIALING && ms_now() - dial_at > 60000) {
            dc_hangup(&dc); rmode = R_CMD; rsay("NO CARRIER");
        }
        if (rmode == R_DATA && r_plus == 3 && ms_now() - r_plus_at >= 1000) {
            r_plus = 0; r_txn = 0; rmode = R_CMD; rsay("OK");
        }

        /* real time: 5 ms per block */
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        double ahead = now / 8000.0 - ((double)(t.tv_sec - t0.tv_sec) + (t.tv_nsec - t0.tv_nsec) / 1e9);
        if (ahead > 0) { struct timespec d = { 0, (long)(ahead * 1e9) }; nanosleep(&d, NULL); }
    }
}
