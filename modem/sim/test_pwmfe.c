/* The codec-less front end (lib/pwmfe.c) on its own:
 *  - PWM out: duty sequence -> the board's two RC stages (470 ohm, 22 nF each) -> in-band SNR
 *  - ADC in: 12-bit ADC with 2 LSB rms noise, the PWM carrier and an out-of-band tone on its pin
 *  - response at 300 Hz and 3400 Hz, rejection of 4.6 kHz (would alias to 3.4 kHz)
 * usage: test_pwmfe */
#include "../lib/pwmfe.h"
#include "channel.h"
#include <stdio.h>
#include <math.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include <string.h>
#include <stdlib.h>

static int fails;
static void check(const char *what, double v, double lim, int above)
{
    int ok = above ? v >= lim : v <= lim;
    printf("%s %-58s %7.1f (%s %.1f)\n", ok ? "PASS" : "FAIL", what, v, above ? ">=" : "<=", lim);
    if (!ok) fails++;
}

/* power of x at f (Goertzel), and total power in [f0,f1] excluding +-15 Hz around fx */
static double tone_pow(const float *x, int n, double fs, double f)
{
    double w = 2 * M_PI * f / fs, c = 2 * cos(w), s1 = 0, s2 = 0;
    for (int i = 0; i < n; i++) { double s = x[i] + c * s1 - s2; s2 = s1; s1 = s; }
    return (s1 * s1 + s2 * s2 - c * s1 * s2) * 2.0 / ((double)n * n);
}
static double band_snr(const float *x, int n, double fs, double fx, double f0, double f1)
{
    double sig = tone_pow(x, n, fs, fx), noise = 0;
    double df = fs / n;
    for (double f = f0; f <= f1; f += df)
        if (fabs(f - fx) > 15) noise += tone_pow(x, n, fs, f);
    return 10 * log10(sig / noise);
}

/* two RC stages at fs, R=470, C=22n (fc ~15 kHz), as on the board */
typedef struct { float a, y1, y2; } rc2_t;
static float rc2(rc2_t *r, float x) { r->y1 += r->a * (x - r->y1); r->y2 += r->a * (r->y1 - r->y2); return r->y2; }

int main(void)
{
    const int N8 = 8000 / 5;                 /* 0.2 s at 8 kHz */
    /* ---- PWM out ---- */
    static pwm_mod_t m;
    pwm_mod_init(&m, 0.95f);
    static int16_t s8[1600];
    static uint16_t duty[1600 * PWMFE_OSR];
    static float ana[1600 * PWMFE_OSR];
    for (int i = 0; i < N8; i++) s8[i] = (int16_t)lrintf(16384 * sin(2 * M_PI * 1000.0 * i / 8000.0));   /* -6 dBFS */
    rc2_t rc = { 1 - expf(-2 * (float)M_PI * 15400.0f / 240000.0f), 0, 0 };
    for (int pass = 0; pass < 2; pass++) {   /* first pass settles the filters */
        pwm_mod_block(&m, s8, N8, duty);
        for (int i = 0; i < N8 * PWMFE_OSR; i++) ana[i] = rc2(&rc, duty[i] / (float)PWMFE_TOP * 3.3f);
    }
    int n = N8 * PWMFE_OSR;
    check("PWM out: SNR 200..4000 Hz, 1 kHz at -6 dBFS (dB)", band_snr(ana, n, 240000, 1000, 200, 4000), 70, 1);
    double vrms = sqrt(tone_pow(ana, n, 240000, 1000) / 2);
    printf("     1 kHz at -6 dBFS = %.3f Vrms at the RC output\n", vrms);
    check("PWM out: carrier left at 240 kHz after the RC stages (mVrms)", 1000 * sqrt(tone_pow(ana, n, 240000, 240000.0 * 0.999) / 2 + 1e-30), 1e9, 0);

    /* ---- ADC in ---- */
    uint32_t rng = 5;
    double fs = 480000;
    int na = N8 * ADCFE_OSR;
    static uint16_t adc[1600 * ADCFE_OSR];
    static int16_t o8[1600 * 2];
    static float of[1600];
    struct { double f, amp, intf; const char *name; } cases[] = {
        { 1000, 600, 0, "1 kHz" }, { 300, 600, 0, "300 Hz" }, { 3400, 600, 0, "3.4 kHz" }, { 4600, 600, 0, "4.6 kHz" }, { 1000, 600, 300, "1 kHz + 12.6 kHz" } };
    double lvl[5];
    for (int c = 0; c < 5; c++) {
        static adc_dec_t d;
        adc_dec_init(&d, 16.0f);
        int got = 0;
        for (int pass = 0; pass < 2; pass++) {
            for (int i = 0; i < na; i++) {
                double t = i / fs;
                double v = 2048 + cases[c].amp * sin(2 * M_PI * cases[c].f * t)
                         + 40 * ((i / 1) % 2 ? 1 : -1)                  /* PWM carrier residue at 240 kHz */
                         + cases[c].intf * sin(2 * M_PI * 12600 * t)     /* would alias to 3.4 kHz */
                         + 2.0 * channel_gauss(&rng);                    /* ADC noise, 2 LSB rms */
                int q = (int)floor(v + 0.5);
                adc[i] = (uint16_t)(q < 0 ? 0 : q > 4095 ? 4095 : q);
            }
            got = adc_dec_block(&d, adc, na, o8);
        }
        for (int i = 0; i < got; i++) of[i] = o8[i];
        lvl[c] = 10 * log10(tone_pow(of, got, 8000, cases[c].f) + 1e-30);
        if (c == 0)
            check("ADC in: SNR 200..3800 Hz, 1 kHz at 600 counts peak (dB)", band_snr(of, got, 8000, 1000, 200, 3800), 55, 1);
        if (c == 4)
            check("ADC in: 12.6 kHz at half the level, left at 3.4 kHz (dB below 1 kHz)",
                  lvl[0] - 10 * log10(tone_pow(of, got, 8000, 3400) + 1e-30), 40, 1);
    }
    check("ADC in: response at 300 Hz relative to 1 kHz (dB)", fabs(lvl[1] - lvl[0]), 0.5, 0);
    check("ADC in: droop at 3.4 kHz relative to 1 kHz (dB)", lvl[0] - lvl[2], 3.0, 0);
    check("ADC in: 4.6 kHz rejected (dB below 1 kHz)", lvl[0] - lvl[3], 40, 1);
    printf("%s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
