/*
 * The USB modem build end to end, with its real front end in the loop:
 *
 *   host (DreamPi's or PicoLink's command sequence) <-> AT layer (lib/atmodem.c)
 *     <-> line (lib/linectl.c, host_control) <-> PWM out / ADC in (lib/pwmfe.c)
 *     <-> analog model of the minimal circuit <-> phone line <-> fake Dreamcast
 *
 * Analog model (docs/usb-modem.md): the PWM pin through two RC stages (470 ohm / 22 nF) and a
 * coupling capacitor drives TIP with ~940 ohm source impedance; the Dreamcast's modem is 600
 * ohm. There is no hybrid: our ADC sees the line itself, our own signal included (0.39 of our
 * output, 0.61 of the Dreamcast's). The ADC sits at mid-rail behind a 22k / 100k+100k divider
 * (x0.69), 12 bits with 2 LSB rms noise at 480 kHz.
 *
 * usage: test_usbmodem [dreampi|picolink] [v32|v22] [snr_db] [ppm] [dtmf|pulse]
 */
#include "../lib/atmodem.h"
#include "../lib/pwmfe.h"
#include "channel.h"
#include "fake_dc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define BLK 40
#define now dc_now
static int fails;

/* ---------------- host side: what dreampi.py / PicoLink's usbmodem.c do ---------------- */
static atm_t at;
static line_t line;
static uint8_t from_modem[1 << 16];
static int nfrom;                      /* bytes received from the modem, not yet looked at */
static bool dcd_now, dcd_was_on;
static int dcd_changes;

static void at_write(void *u, const uint8_t *p, size_t n)
{
    (void)u;
    for (size_t i = 0; i < n; i++) if (nfrom < (int)sizeof from_modem) from_modem[nfrom++] = p[i];
}
static void at_dcd(void *u, bool on) { (void)u; if (on != dcd_now) dcd_changes++; dcd_now = on; if (on) dcd_was_on = true; }

static uint8_t to_modem[1 << 16];
static int nto;
static void host_send(const void *p, int n) { memcpy(to_modem + nto, p, n); nto += n; }
static void host_cmd(const char *c) { host_send(c, (int)strlen(c)); host_send("\r\n", 2); printf("  %7.3f s  [HOST] %s\n", now / 8000.0, c); }
static void host_flush(void)
{
    if (!nto) return;
    size_t k = atm_host_input(&at, to_modem, nto, (uint32_t)(now / 8));
    memmove(to_modem, to_modem + k, nto - k);
    nto -= (int)k;
}

/* the modem's answer so far contains `what` (and drop everything up to it) */
static bool got(const char *what)
{
    int w = (int)strlen(what);
    for (int i = 0; i + w <= nfrom; i++)
        if (!memcmp(from_modem + i, what, w)) {
            char shown[80]; int k = 0;
            for (int j = 0; j < i + w && k < 70; j++) {
                uint8_t c = from_modem[j];
                if (c >= 32 && c < 127) shown[k++] = (char)c;
                else if (c == 0x10) { shown[k++] = '<'; shown[k++] = 'D'; shown[k++] = '>'; }
            }
            shown[k] = 0;
            printf("  %7.3f s  [MDM]  %s\n", now / 8000.0, shown);
            memmove(from_modem, from_modem + i + w, nfrom - i - w);
            nfrom -= i + w;
            return true;
        }
    return false;
}

static int16_t sine800[800];
static uint8_t tone_sample(uint32_t i)
{
    /* PicoLink's dial tone table: 350 + 440 Hz, 8-bit unsigned, never DLE */
    int v = 128 + (sine800[(i * 35u) % 800] * 40 + sine800[(i * 44u) % 800] * 40) / 32767;
    return (uint8_t)(v == 0x10 ? 0x11 : v);
}

typedef enum { H_RESET, H_VOICE, H_TONE, H_STOP, H_RESET2, H_WAIT8, H_ATA, H_DATA, H_HANGUP, H_DONE } hstate_t;
static hstate_t hs;
static int hstep;
static long hwait;                     /* sample time the current step started */
static char digits[64];
static int ndig;
static long last_digit;
static uint32_t tone_i;
static int echoed;
static bool picolink;
static int connect_rate;
static bool saw_no_carrier;
static long dtr_back = -1;

static bool timeout(double s) { return now - hwait > (long)(s * 8000); }
static void next(hstate_t s) { hs = s; hstep = 0; hwait = now; }

static void host_run(void)
{
    switch (hs) {
    case H_RESET:   /* ATZ0, (1 s), AT&F0, ATE0W2 */
        if (hstep == 0) { host_cmd("ATZ0"); hstep = 1; hwait = now; }
        else if (hstep == 1 && got("OK")) { hstep = 2; hwait = now; }
        else if (hstep == 2 && timeout(1.0)) { host_cmd("AT&F0"); hstep = 3; }
        else if (hstep == 3 && got("OK")) { host_cmd("ATE0W2"); hstep = 4; }
        else if (hstep == 4 && got("OK")) next(H_VOICE);
        else if (timeout(5)) { printf("FAIL host: no OK in reset step %d\n", hstep); fails++; next(H_DONE); }
        break;
    case H_VOICE:
        if (hstep == 0) { host_cmd("AT+FCLASS=8"); hstep = 1; }
        else if (hstep == 1 && got("OK")) { host_cmd("AT+VLS=1"); hstep = 2; }
        else if (hstep == 2 && got("OK")) {
            if (picolink) { host_cmd("AT+VSM=?"); hstep = 3; }
            else { host_cmd("AT+VSM=1,8000"); hstep = 4; }
        }
        else if (hstep == 3 && got("8-BIT UNSIGNED PCM") && got("OK")) { host_cmd("AT+VSM=1,8000"); hstep = 4; }
        else if (hstep == 4 && got("OK")) { host_cmd("AT+VTX"); hstep = 5; }
        else if (hstep == 5 && got("CONNECT")) next(H_TONE);
        else if (timeout(5)) { printf("FAIL host: voice mode step %d\n", hstep); fails++; next(H_DONE); }
        break;
    case H_TONE:
        /* keep about 250 ms of tone queued (dreampi writes 1000 bytes every 125 ms) */
        while (nto < 2000) { uint8_t b = tone_sample(tone_i++); host_send(&b, 1); }
        for (int i = 0; i + 1 < nfrom; i++)
            if (from_modem[i] == 0x10) {
                char c = (char)from_modem[i + 1];
                if ((c >= '0' && c <= '9') || c == '*' || c == '#') {
                    digits[ndig++] = c; digits[ndig] = 0; last_digit = now;
                    printf("  %7.3f s  [HOST] heard <DLE>%c\n", now / 8000.0, c);
                }
                memmove(from_modem + i, from_modem + i + 2, nfrom - i - 2); nfrom -= 2; i--;
            }
        if (ndig && now - last_digit > 2 * 8000) {
            printf("  %7.3f s  [HOST] number \"%s\"\n", now / 8000.0, digits);
            nto = 0;                               /* the tone not yet taken is thrown away */
            next(H_STOP);
        }
        if (timeout(60)) { printf("FAIL host: no digits\n"); fails++; next(H_DONE); }
        break;
    case H_STOP:    /* stop_dial_tone(): \0 DLE ETX \r\n, 1 s, +++, 1 s, ATH0 */
        if (hstep == 0) { host_send("\0\x10\x03\r\n", 5); hstep = 1; hwait = now; }
        else if (hstep == 1 && timeout(1.0)) { host_send("+++", 3); hstep = 2; hwait = now; }
        else if (hstep == 2 && timeout(1.0)) { host_cmd("ATH0"); hstep = 3; }
        else if (hstep == 3 && got("OK")) next(H_RESET2);
        else if (timeout(5)) { printf("FAIL host: stop step %d\n", hstep); fails++; next(H_DONE); }
        break;
    case H_RESET2:
        if (hstep == 0) { nfrom = 0; host_cmd("ATZ0"); hstep = 1; hwait = now; }
        else if (hstep == 1 && got("OK")) { hstep = 2; hwait = now; }
        else if (hstep == 2 && timeout(1.0)) { host_cmd("AT&F0"); hstep = 3; }
        else if (hstep == 3 && got("OK")) { host_cmd("ATE0W2"); hstep = 4; }
        else if (hstep == 4 && got("OK")) next(H_WAIT8);
        else if (timeout(5)) { printf("FAIL host: reset 2 step %d\n", hstep); fails++; next(H_DONE); }
        break;
    case H_WAIT8:   /* answer 8 s after the last digit */
        if (now - last_digit > 8 * 8000) { host_cmd("ATA"); next(H_ATA); }
        break;
    case H_ATA:
        for (int i = 0; i + 7 <= nfrom; i++)
            if (!memcmp(from_modem + i, "CONNECT", 7)) {
                int e = i + 7;
                while (e < nfrom && from_modem[e] != '\n') e++;
                if (e >= nfrom) break;                   /* the line is not complete yet */
                connect_rate = atoi((const char *)from_modem + i + 7);
                printf("  %7.3f s  [MDM]  CONNECT %d\n", now / 8000.0, connect_rate);
                memmove(from_modem, from_modem + e + 1, nfrom - e - 1);
                nfrom -= e + 1;
                printf("  %7.3f s  [HOST] connected, DCD %s\n", now / 8000.0, dcd_now ? "on" : "OFF");
                if (!picolink) {                         /* dreampi closes the port, pppd opens it again */
                    atm_set_dtr(&at, false);
                    dtr_back = now + 8000 * 3 / 10;
                }
                next(H_DATA);
                break;
            }
        if (hs == H_ATA && got("NO CARRIER")) { printf("FAIL host: NO CARRIER after ATA\n"); fails++; next(H_DONE); }
        if (hs == H_ATA && timeout(70)) { printf("FAIL host: no CONNECT\n"); fails++; next(H_DONE); }
        break;
    case H_DATA:    /* pppd's place: echo everything back; the call ends with NO CARRIER */
        if (dtr_back >= 0 && now >= dtr_back) { atm_set_dtr(&at, true); dtr_back = -1; printf("  %7.3f s  [HOST] port open again (pppd)\n", now / 8000.0); }
        if (dtr_back >= 0) break;                    /* nobody reads while the port is closed */
        if (nfrom) {
            static const char nc[] = "\r\nNO CARRIER\r\n";
            int keep = 0;
            for (int i = 0; i + (int)sizeof nc - 1 <= nfrom; i++)
                if (!memcmp(from_modem + i, nc, sizeof nc - 1)) {
                    host_send(from_modem, i); echoed += i;
                    printf("  %7.3f s  [MDM]  NO CARRIER\n", now / 8000.0);
                    saw_no_carrier = true; nfrom = 0;
                    next(H_HANGUP);
                    return;
                }
            /* hold back a partial "\r\nNO..." at the end */
            for (int k = 1; k < (int)sizeof nc - 1 && k <= nfrom; k++)
                if (!memcmp(from_modem + nfrom - k, nc, k)) keep = k;
            host_send(from_modem, nfrom - keep); echoed += nfrom - keep;
            memmove(from_modem, from_modem + nfrom - keep, keep); nfrom = keep;
        }
        if (timeout(60)) { printf("FAIL host: the call did not end\n"); fails++; next(H_DONE); }
        break;
    case H_HANGUP:
        if (hstep == 0) { host_cmd("ATH0"); hstep = 1; }
        else if (hstep == 1 && got("OK")) next(H_DONE);
        else if (timeout(3)) { printf("FAIL host: no OK to ATH0 after the call\n"); fails++; next(H_DONE); }
        break;
    case H_DONE:
        break;
    }
}

/* ---------------- the line side ---------------- */
static void on_event(void *u, line_event_t ev, int arg, const char *str)
{
    (void)u;
    switch (ev) {
    case LEV_STATE:   printf("  %7.3f s  [LINE] %s\n", now / 8000.0, str); break;
    case LEV_CONNECT: printf("  %7.3f s  [LINE] CONNECT %d %s\n", now / 8000.0, arg, str ? str : ""); break;
    case LEV_NO_CARRIER: printf("  %7.3f s  [LINE] NO CARRIER\n", now / 8000.0); break;
    default: break;
    }
    atm_line_event(&at, ev, arg, str);
}

typedef struct { float a, y1, y2; } rc2_t;
static float rc2(rc2_t *r, float x) { r->y1 += r->a * (x - r->y1); r->y2 += r->a * (r->y1 - r->y2); return r->y2; }

int main(int argc, char **argv)
{
    picolink = argc > 1 && !strcmp(argv[1], "picolink");
    bool use32 = !(argc > 2 && !strcmp(argv[2], "v22"));
    float snr = argc > 3 ? (float)atof(argv[3]) : 40;
    float ppm = argc > 4 ? (float)atof(argv[4]) : 50;
    int dmode = argc > 5 && !strcmp(argv[5], "pulse") ? 1 : 0;
    for (int i = 0; i < 800; i++) sine800[i] = (int16_t)lrint(32767 * sin(2 * M_PI * i / 800));

    line_config_t cfg;
    line_config_defaults(&cfg);
    cfg.host_control = true;
    cfg.tx_dbfs = -6.0f;
    cfg.event = on_event;
    line_init(&line, &cfg);
    atm_io_t io = { .write = at_write, .set_dcd = at_dcd };
    atm_init(&at, &line, &io, "RP2350 soft modem");

    static dc_t dc;
    dc_init(&dc, dmode, use32, false);
    dc.number = "0311";                    /* a DreamPi-style number */
    dc.hold_ms = 22000;                    /* a few seconds of data after CONNECT */
    tonedet_init(&dc.dt, 440.0f, 160);     /* the host's dial tone is 350 + 440 Hz */
    dc.dt_ratio = 0.3f;

    static pwm_mod_t pm;
    static adc_dec_t ad;
    pwm_mod_init(&pm, 0.95f);
    adc_dec_init(&ad, 16.0f);
    rc2_t rc = { 1 - expf(-2 * (float)M_PI * 15400.0f / 240000.0f), 1.65f, 1.65f };
    float hp = 1.65f;                      /* coupling capacitor (DC level it has charged to) */
    channel_t up, down;
    channel_init(&up, 1, snr, ppm, 60, 7);
    channel_init(&down, 1, snr, -ppm, 60, 9);
    uint32_t rng = 11;

    int16_t l_tx[BLK] = { 0 }, l_rx[BLK], d_tx[BLK] = { 0 }, d_rx[BLK];
    static uint16_t duty[BLK * PWMFE_OSR], adc[BLK * ADCFE_OSR];
    static float vac[BLK * PWMFE_OSR];
    float fu[BLK], fd[BLK], last_up = 0;
    int16_t to_dc8[BLK];
    float adc_peak = 0;

    for (now = 0; now < 8000L * 120 && hs != H_DONE; now += BLK) {
        /* our output: PWM -> RC -> coupling capacitor */
        pwm_mod_block(&pm, l_tx, BLK, duty);
        for (int i = 0; i < BLK * PWMFE_OSR; i++) {
            float v = rc2(&rc, duty[i] * (3.3f / PWMFE_TOP));
            hp += 0.0002f * (v - hp);
            vac[i] = v - hp;
        }
        /* the Dreamcast's output through the line */
        channel_run(&up, d_tx, fu, BLK);
        /* our ADC at 480 kHz */
        for (int s = 0; s < BLK; s++) {
            float a = last_up, b = fu[s] / 32767.0f;
            for (int j = 0; j < ADCFE_OSR; j++) {
                float vdc = a + (b - a) * (j + 1) / (float)ADCFE_OSR;
                float node = 0.39f * vac[s * PWMFE_OSR + j / 2] + 0.61f * vdc;
                float cnt = (1.65f + 0.69f * node) * (4096.0f / 3.3f) + 2.0f * channel_gauss(&rng);
                if (fabsf(0.69f * node) * (4096.0f / 3.3f) > adc_peak) adc_peak = fabsf(0.69f * node) * (4096.0f / 3.3f);
                int q = (int)floorf(cnt + 0.5f);
                adc[s * ADCFE_OSR + j] = (uint16_t)(q < 0 ? 0 : q > 4095 ? 4095 : q);
            }
            last_up = b;
        }
        adc_dec_block(&ad, adc, BLK * ADCFE_OSR, l_rx);
        /* what reaches the Dreamcast: our part of the line voltage, averaged per 8 kHz sample */
        for (int s = 0; s < BLK; s++) {
            float acc = 0;
            for (int j = 0; j < PWMFE_OSR; j++) acc += vac[s * PWMFE_OSR + j];
            to_dc8[s] = dsp_sat16(0.39f * acc / PWMFE_OSR * 32767.0f);
        }
        channel_run(&down, to_dc8, fd, BLK);
        const float dc_echo = powf(10.0f, -10.0f / 20.0f);
        for (int i = 0; i < BLK; i++) d_rx[i] = dsp_sat16(fd[i] + dc_echo * d_tx[i]);

        line_process(&line, l_rx, l_tx, BLK, dc.offhook);
        dc_run(&dc, d_rx, d_tx, BLK);
        for (int ms = 0; ms < BLK / 8; ms++) atm_poll(&at, (uint32_t)(now / 8 + ms));
        host_run();
        host_flush();
    }

    int plen = (int)strlen(dc.payload);
    bool echo_ok = dc.ngot >= plen && !memcmp(dc.got, dc.payload, plen);
    bool num_ok = !strcmp(digits, dc.number);
    printf("ADC peak %.0f counts of 2048\n", adc_peak);
    printf("number %s (%s), CONNECT %d, payload back %d/%d %s, NO CARRIER %s, DCD on in call %s and off after %s\n",
           digits, num_ok ? "ok" : "WRONG", connect_rate, dc.ngot, plen, echo_ok ? "match" : "MISMATCH",
           saw_no_carrier ? "yes" : "no", dcd_was_on ? "yes" : "no", !dcd_now ? "yes" : "no");
    bool ok = !fails && num_ok && connect_rate >= (use32 ? 4800 : 1200) && echo_ok && saw_no_carrier && dcd_was_on && !dcd_now && hs == H_DONE;
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
