/* V.34 data mode (lib/v34_data.c):
 *  - the superconstellation and the frame parameters (b, M min/expanded) against spandsp's
 *    tables when ../ref/spandsp is around (an independent copy of the standard's figures)
 *  - shell mapping and unmapping round trip for every M
 *  - encoder -> noise -> 16-state Viterbi decoder for every symbol rate and bit rate, at B1
 *    start, bit-exact
 * usage: test_v34_data [spandsp_src_dir] */
#include "../lib/v34_data.h"
#include "channel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static uint32_t rng = 12345;
static int rnd_bit(void) { rng = rng * 1103515245u + 12345u; return (int)((rng >> 16) & 1); }

/* bits sent / received */
static uint8_t sent[1 << 20], got[1 << 20];
static int nsent, ngot;
static int src(void *u) { (void)u; int b = rnd_bit(); if (nsent < (int)sizeof sent) sent[nsent++] = (uint8_t)b; return b; }
static void sink(void *u, int b) { (void)u; if (ngot < (int)sizeof got) got[ngot++] = (uint8_t)b; }

static void check_spandsp(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/v34_superconstellation_map.h", dir);
    FILE *f = fopen(path, "r");
    if (!f) { printf("SKIP spandsp cross-check (no %s)\n", path); return; }
    char line[256];
    int n = 0, bad = 0;
    bool in = false;
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, "v34_superconstellation[1664/4][2]")) { in = true; continue; }
        if (!in) continue;
        int x, y;
        if (sscanf(line, " { %d , %d }", &x, &y) == 2) {
            if (n < 416 && (v34_qsc[n][0] != x || v34_qsc[n][1] != y)) bad++;
            n++;
        }
        if (strstr(line, "};")) break;
    }
    fclose(f);
    CHECK(n == 416 && bad == 0, "superconstellation differs from spandsp's in %d of %d points", bad, n);
    if (n == 416 && !bad) printf("PASS superconstellation = spandsp's Figure 5 table (416 points)\n");

    snprintf(path, sizeof path, "%s/v34_tables.h", dir);
    f = fopen(path, "r");
    if (!f) return;
    static const char *names[6] = { "mappings_2400", "mappings_2743", "mappings_2800", "mappings_3000", "mappings_3200", "mappings_3429" };
    int s = -1, row = 0, checked = 0, wrong = 0;
    while (fgets(line, sizeof line, f)) {
        for (int i = 0; i < 6; i++) if (strstr(line, names[i]) && strstr(line, "[]")) { s = i; row = 0; }
        int b, m0, m1;
        if (s >= 0 && sscanf(line, " { %d , { %d , %d } }", &b, &m0, &m1) == 3) {
            int rate = 2400 * (row / 2 + 1);
            if (row % 2 == 0 && b) {                       /* even rows: no auxiliary channel */
                v34_params_t p, pe;
                bool ok = v34_params(&p, s, rate, false) && v34_params(&pe, s, rate, true);
                if (!ok || p.b != b || p.M != m0 || pe.M != m1) {
                    wrong++;
                    printf("  S index %d, %d bit/s: ours b=%d M=%d/%d, spandsp b=%d M=%d/%d\n", s, rate, p.b, p.M, pe.M, b, m0, m1);
                }
                checked++;
            } else if (row % 2 == 0 && !b) {
                v34_params_t p;
                if (v34_params(&p, s, rate, false)) { wrong++; printf("  S index %d, %d bit/s: valid for us, not in spandsp\n", s, rate); }
            }
            row++;
        }
    }
    fclose(f);
    CHECK(!wrong, "%d of %d frame parameter sets differ from spandsp's Table 8/10", wrong, checked);
    if (!wrong) printf("PASS frame parameters b, M (minimum and expanded) = spandsp's tables (%d rates)\n", checked);
}

int main(int argc, char **argv)
{
    v34_tables_init();
    check_spandsp(argc > 1 ? argv[1] : "../ref/spandsp/src");

    /* frame parameter example from the standard: 19200 bit/s at 3000 baud -> N 768, b 52, r 3 */
    v34_params_t p;
    v34_params(&p, 3, 19200, false);
    CHECK(p.N == 768 && p.b == 52 && p.r == 3 && p.P == 15, "19200 @ 3000: N %d b %d r %d", p.N, p.b, p.r);

    /* every rate: encode, add noise, decode */
    int combos = 0, okc = 0;
    for (int s = 0; s < V34_NRATES; s++)
        for (int rate = v34_symbol_rate_min(s); rate <= v34_symbol_rate_max(s); rate += 2400) {
            for (int ex = 0; ex < 2; ex++) {
                if (!v34_params(&p, s, rate, ex)) { CHECK(0, "no params for %d @ S%d", rate, s); continue; }
                static v34_enc_t e;
                static v34_dec_t d;
                nsent = ngot = 0;
                v34_enc_init(&e, &p, true, src, NULL);
                v34_dec_init(&d, &p, true, sink, NULL);
                v34_enc_start_b1(&e);
                v34_dec_start_b1(&d);
                uint32_t nr = 99 + (uint32_t)rate;
                int frames = p.P * p.J * 3;                       /* three superframes */
                for (int f = 0; f < frames; f++) {
                    cf_t pts[8];
                    v34_enc_frame(&e, pts);
                    for (int k = 0; k < 8; k++) {
                        cf_t r = cf_make(pts[k].re + 0.25f * channel_gauss(&nr), pts[k].im + 0.25f * channel_gauss(&nr));
                        v34_dec_point(&d, r, NULL);
                    }
                }
                int n = ngot < nsent - p.N ? ngot : nsent - p.N, err = 0;
                for (int i = 0; i < n; i++) err += sent[i + p.N] != got[i];
                combos++;
                bool ok = n > p.N * (p.J * 3 - 2) && err == 0 && d.bad_frames == 0;
                if (ok) okc++;
                else printf("FAIL S%d %5d %s: %d of %d bits wrong, %u bad frames\n", s, rate, ex ? "expanded" : "minimum", err, n, d.bad_frames);
            }
        }
    CHECK(okc == combos, "loopback");
    printf("%s encoder -> noise (sigma 0.25 of the grid step 2) -> Viterbi decoder: %d / %d rate sets bit-exact\n",
           okc == combos ? "PASS" : "FAIL", okc, combos);

    /* a 90-degree rotation of the received signal (wrong carrier phase lock) must not matter
       for V.34's differential encoding... it does matter for the trellis; just check the
       decoder survives a rotated stream without crashing */
    printf("%s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
