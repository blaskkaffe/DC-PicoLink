/* Host test: the cable's wire rate equals the rate dcload-serial really sets on
   the DC, for every host request above 115200.
   gcc -O1 -I. test/test_baud.c && ./a.out */
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#define DC_BAUD_MATCH 1
#include "baud_model.h"

/* dcload-serial target-src/dcload/scif.c: *SCBRR2 = (50 * 1000000) / (32 * bps) - 1; */
static double dcload_rate(unsigned int bps) {
    volatile unsigned char scbrr = (50 * 1000000) / (32 * bps) - 1;
    return 50e6 / (32.0 * (scbrr + 1));
}

int main(void) {
    unsigned fails = 0, n = 0;
    for (uint32_t req = 115201; req <= 4000000; req++, n++) {
        double want = dcload_rate(req), got = dc_effective_baud(req);
        if (fabs(got / want - 1.0) > 1e-6) { if (fails++ < 10) printf("FAIL %u: cable %.1f, DC %.1f\n", req, got, want); }
    }
    struct { uint32_t req; double rate; bool wrap; } spot[] = {
        { 230400, 260416.7, false }, { 500000, 520833.3, false }, { 781250, 781250, false },
        { 1500000, 1562500, false }, { 1562500, 1562500, false }, { 1600000, 6103.5, true }, { 3000000, 6103.5, true } };
    for (unsigned i = 0; i < sizeof spot / sizeof *spot; i++) {
        double got = dc_effective_baud(spot[i].req);
        bool ok = fabs(got - spot[i].rate) < 1 && baud_wrapped == spot[i].wrap;
        printf("%s -b %u -> %.1f baud%s\n", ok ? "PASS" : "FAIL", spot[i].req, got, baud_wrapped ? " (wrapped, warned)" : "");
        fails += !ok;
    }
    {   /* auto-baud guard: windows of 32 low-pulse widths at 250 MHz, 16 loop counts per us... widths in meter cycles */
        uint32_t bit = 250000000u / 120192u, w[32];
        for (int i = 0; i < 32; i++) w[i] = 9 * bit;                       /* all-zero bytes: only 9-bit lows */
        bool ok = !abw_usable(w, 32);
        for (int i = 0; i < 32; i++) w[i] = bit;                           /* 0xFF bytes: only 1-bit lows */
        ok = ok && !abw_usable(w, 32);
        for (int i = 0; i < 32; i++) w[i] = (1 + i % 3) * bit;             /* ordinary data: 1..3 bit lows */
        ok = ok && abw_usable(w, 32);
        for (int i = 0; i < 32; i++) w[i] = (i % 2 ? 2 : 1) * bit;         /* 0x7E flags: 1 and 2 bit lows */
        ok = ok && abw_usable(w, 32);
        printf("%s auto-baud ignores windows of equal pulses (zero bytes), accepts mixed data\n", ok ? "PASS" : "FAIL");
        fails += !ok;
    }
    {
        bool ok = ab_fraction(120192, 57870) && ab_fraction(120192, 60096) && ab_fraction(120192, 9766) && ab_fraction(1562500, 520833)
                  && !ab_fraction(120192, 115200) && !ab_fraction(1562500, 1500000) && !ab_fraction(120192, 156250)
                  && !ab_fraction(57870, 120192) && !ab_fraction(520833, 781250) && !ab_fraction(260417, 223214);
        printf("%s auto-baud is slow to follow a rate that is a whole fraction of the wire rate\n", ok ? "PASS" : "FAIL");
        fails += !ok;
    }
    {   /* follow decision: a game at 111607 (115200 asked) on a 57600 wire, bursts whose windows
           alternate between the true rate and half of it (no 1-bit pulses), framing errors now and then */
        abc_t c = {0}; uint32_t fe = 0; int followed = -1;
        for (int i = 0; i < 20 && followed < 0; i++) {
            float r = i % 2 ? 55800.0f : 111186.0f;
            if (i % 3 == 2) fe++;
            if (abc_step(&c, r, 57600, false, fe)) followed = i;
        }
        bool ok = followed >= 0 && followed < 6;
        /* the same with half-rate windows first */
        abc_t c2 = {0}; fe = 0; int f2 = -1;
        for (int i = 0; i < 20 && f2 < 0; i++) { if (i % 3 == 2) fe++; if (abc_step(&c2, i % 2 ? 111186.0f : 55800.0f, 57600, false, fe)) f2 = i; }
        ok = ok && f2 >= 0 && f2 < 7;
        /* DC at exactly twice the wire: its half-rate windows read as the wire rate and must not reset it */
        abc_t c3 = {0}; fe = 0; int f3 = -1;
        for (int i = 0; i < 20 && f3 < 0; i++) { if (i % 3 == 2) fe++; if (abc_step(&c3, i % 2 ? 57600.0f : 115200.0f, 57600, false, fe)) f3 = i; }
        ok = ok && f3 >= 0 && f3 < 7;
        /* a DC at the wire rate is never followed, whatever single odd windows say */
        abc_t c4 = {0}; bool any = false;
        for (int i = 0; i < 40; i++) any |= abc_step(&c4, i % 7 == 3 ? 28800.0f : 57600.0f, 57600, true, (uint32_t)i);
        ok = ok && !any;
        /* one clean mis-measured window cannot retune a working link (needs 4 agreeing) */
        abc_t c5 = {0}; int f5 = -1;
        for (int i = 0; i < 4 * AB_W32 && f5 < 0; i++) if (abc_step(&c5, 120192, 115200, true, 0)) f5 = i;
        ok = ok && f5 == 4 * AB_W32 - 1;
        /* a DC that really went to half the wire rate (dccheck's 57600 step after 115200: wire 120192):
           its bytes break (framing errors): 3 since the candidate began are the proof (AB_FE_FAST), here at
           the 2nd window (2026-12-17; 3 windows before) */
        abc_t c6 = {0}; int f6 = -1; fe = 0;
        for (int i = 0; i < 16 && f6 < 0; i++) { fe += 3; if (abc_step(&c6, 57703.0f, 120192, true, fe)) f6 = i; }
        ok = ok && f6 == 1;
        /* many framing errors (every byte breaks, 2026-12-13): 2 agreeing windows; one stray error a
           window is not that proof: still 3 */
        abc_t c10 = {0}; int f10 = -1; fe = 0;
        for (int i = 0; i < 16 && f10 < 0; i++) { fe += 5; if (abc_step(&c10, 57703.0f, 120192, true, fe)) f10 = i; }
        abc_t c11 = {0}; int f11 = -1; fe = 0;
        for (int i = 0; i < 16 && f11 < 0; i++) { fe += 1; if (abc_step(&c11, 57703.0f, 120192, true, fe)) f11 = i; }
        printf("%s auto-baud: half rate with many framing errors followed after %d windows, with one a window after %d\n",
               f10 == 1 && f11 == 2 ? "PASS" : "FAIL", f10 + 1, f11 + 1);
        ok = ok && f10 == 1 && f11 == 2;
        /* faster: two clean windows well above the wire (one alone is not enough: it misread 1562500 in the sim) */
        { abc_t cu = {0}; bool u1 = abc_step(&cu, 259300.0f, 57870, true, 0), u2 = abc_step(&cu, 259500.0f, 57870, true, 0);
          printf("%s auto-baud: a faster Dreamcast followed on the 2nd clean window\n", !u1 && u2 ? "PASS" : "FAIL");
          ok = ok && !u1 && u2; }
        /* two stray framing errors on a working link (noise, a boot message) are no proof: a half-rate
           window run without more errors still needs the 16 windows */
        { abc_t cs = {0}; int fs = -1; uint32_t e2 = 0;
          for (int i = 0; i < 40 && fs < 0; i++) { if (i == 1 || i == 5) e2++; if (abc_step(&cs, 57703.0f, 120192, true, e2)) fs = i; }
          printf("%s auto-baud: 2 stray framing errors are no proof: a half-rate follow still needs 3 windows (window %d)\n", fs >= 2 ? "PASS" : "FAIL", fs + 1);
          ok = ok && fs >= 2; }
        /* the same windows without framing errors (a DC at the wire rate sending no 1-bit pulses): 16 needed */
        abc_t c7 = {0}; int f7 = -1;
        for (int i = 0; i < 40 && f7 < 0; i++) if (abc_step(&c7, 57703.0f, 120192, true, 0)) f7 = i;
        ok = ok && f7 == 16 * AB_W32 - 1;
        /* the first run after start: the wire at the cable's own 115200 (111607), a candidate at the DC's
           real ~119835 left unfinished by a short AT exchange, then the DC goes to 57600 */
        abc_t c8 = {0}; int f8 = -1; fe = 0;
        abc_step(&c8, 119835.0f, 111607, false, fe);           /* one window of the 115200 "AT": candidate */
        for (int i = 0; i < 16 && f8 < 0; i++) { fe += 3; if (abc_step(&c8, 57703.0f, 111607, true, fe)) f8 = i; }
        ok = ok && f8 >= 0 && f8 <= 4;
        /* same, but the slow windows bring no framing errors (the DC still at ~119835, no 1-bit pulses): never */
        abc_t c9 = {0}; int f9 = -1;
        abc_step(&c9, 119835.0f, 111607, false, 0);
        for (int i = 0; i < 40 && f9 < 0; i++) if (abc_step(&c9, 57703.0f, 111607, true, 0)) f9 = i;
        ok = ok && f9 < 0;
        printf("%s auto-baud: half rate under an unfinished candidate followed after %d windows (with framing errors), %s without\n",
               (f8 >= 0 && f8 <= 4 && f9 < 0) ? "PASS" : "FAIL", f8 + 1, f9 < 0 ? "never" : "WRONGLY");
        printf("%s auto-baud: half-rate DC with framing errors followed after %d windows, without after %d\n",
               (f6 == 1 && f7 == 16 * AB_W32 - 1) ? "PASS" : "FAIL", f6 + 1, f7 + 1);
        printf("%s auto-baud follows a DC whose windows alternate with half its rate (followed after %d/%d/%d windows)\n",
               ok ? "PASS" : "FAIL", followed + 1, f2 + 1, f3 + 1);
        fails += !ok;
    }
    dc_effective_baud(115200);
    if (baud_wrapped) { printf("FAIL wrap flag stuck\n"); fails++; }
    printf(fails ? "FAILED: %u\n" : "OK: %u requests match dcload's DC rate\n", fails ? fails : n);
    return fails != 0;
}
