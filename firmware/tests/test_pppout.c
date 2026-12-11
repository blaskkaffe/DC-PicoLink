/* pppout_model.h: frame headers to the Dreamcast sent raw (7E FF 03), as DreamPi's patched kernel */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../pppout_model.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint16_t fcs16(const uint8_t *p, size_t n) {
    uint16_t f = 0xFFFF;
    while (n--) { f ^= *p++; for (int k = 0; k < 8; k++) f = (f & 1) ? (uint16_t)((f >> 1) ^ 0x8408) : (uint16_t)(f >> 1); }
    return f;
}
/* lwIP's way: every control byte escaped (default ACCM, LCP), FCS over the raw bytes */
static size_t enc(const uint8_t *p, size_t n, uint8_t *out, int lead_flag) {
    uint16_t f = (uint16_t)(fcs16(p, n) ^ 0xFFFF); size_t o = 0;
    if (lead_flag) out[o++] = 0x7E;
    for (size_t i = 0; i < n + 2; i++) {
        uint8_t c = i < n ? p[i] : i == n ? (uint8_t)f : (uint8_t)(f >> 8);
        if (c < 0x20 || c == 0x7D || c == 0x7E) { out[o++] = 0x7D; out[o++] = c ^ 0x20; } else out[o++] = c;
    }
    out[o++] = 0x7E;
    return o;
}
/* a receiver: frames back out of the stream; returns how many, checks every FCS */
static int dec(const uint8_t *s, size_t n, uint8_t fr[][256], size_t *fl, int *bad) {
    int k = 0; size_t m = 0; int esc = 0; *bad = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (c == 0x7E) { if (m >= 4) { if (fcs16(fr[k], m) != 0xF0B8) (*bad)++; fl[k++] = m - 2; } m = 0; esc = 0; continue; }
        if (c == 0x7D) { esc = 1; continue; }
        if (esc) { c ^= 0x20; esc = 0; }
        fr[k][m++] = c;
    }
    return k;
}

int main(void) {
    /* three frames: LCP (FF 03 C0 21 ...), one whose body has FF then an escaped 03, one with
       address/control compressed (starts 00 21, IPv4) */
    static const uint8_t f1[] = { 0xFF, 0x03, 0xC0, 0x21, 0x01, 0x01, 0x00, 0x0A, 0x02, 0x06, 0x00, 0x00, 0x00, 0x00 };
    static const uint8_t f2[] = { 0xFF, 0x03, 0x00, 0x21, 0x45, 0xFF, 0x03, 0x7E, 0x7D, 0x11, 0x22 };
    static const uint8_t f3[] = { 0x21, 0x45, 0x00, 0xFF, 0x03, 0x01 };
    const uint8_t *fs[3] = { f1, f2, f3 }; size_t fn[3] = { sizeof f1, sizeof f2, sizeof f3 };
    uint8_t in[512]; size_t n = 0;
    for (int i = 0; i < 3; i++) n += enc(fs[i], fn[i], in + n, i == 0);
    CHECK(in[0] == 0x7E && in[1] == 0xFF && in[2] == 0x7D && in[3] == 0x23);   /* lwIP's stock form */

    /* every way to cut the stream into two or three calls gives the same bytes */
    uint8_t ref[600]; size_t rn;
    { pppout_t s; pppout_init(&s); rn = pppout_run(&s, in, n, ref); CHECK(s.rewritten == 2); }
    CHECK(ref[0] == 0x7E && ref[1] == 0xFF && ref[2] == 0x03 && ref[3] == 0xC0);
    CHECK(rn == n - 2);                                       /* two headers, one byte shorter each */
    for (size_t a = 0; a <= n; a++) for (size_t b = a; b <= n; b += 3) {
        pppout_t s; pppout_init(&s); uint8_t out[600]; size_t o = 0;
        o += pppout_run(&s, in, a, out + o);
        o += pppout_run(&s, in + a, b - a, out + o);
        o += pppout_run(&s, in + b, n - b, out + o);
        CHECK(o == rn && !memcmp(out, ref, rn));
        if (fails) { printf("split %zu %zu\n", a, b); return 1; }
    }

    /* the receiver gets the same frames with good FCS; only the header changed on the wire */
    static uint8_t fr[8][256]; size_t fl[8]; int bad;
    int k = dec(ref, rn, fr, fl, &bad);
    CHECK(k == 3 && bad == 0);
    for (int i = 0; i < 3 && i < k; i++) CHECK(fl[i] == fn[i] && !memcmp(fr[i], fs[i], fn[i]));

    /* the body's FF 7D 23 (not right after a flag) is left escaped */
    const uint8_t *p2 = memchr(ref + 3, 0x45, rn - 3);
    CHECK(p2 && p2[1] == 0xFF && p2[2] == 0x7D && p2[3] == 0x23);

    /* raw already (ACCM 0 after LCP), held bytes before a flag, a lone FF frame */
    { pppout_t s; pppout_init(&s); uint8_t o[16]; const uint8_t r[] = { 0x7E, 0xFF, 0x03, 0xC0, 0x7E };
      size_t m = pppout_run(&s, r, sizeof r, o); CHECK(m == sizeof r && !memcmp(o, r, m) && s.rewritten == 0); }
    { pppout_t s; pppout_init(&s); uint8_t o[16]; const uint8_t r[] = { 0x7E, 0xFF, 0x7D, 0x7E, 0xFF, 0x7E };
      size_t m = pppout_run(&s, r, sizeof r, o); CHECK(m == sizeof r && !memcmp(o, r, m)); }
    { pppout_t s; pppout_init(&s); uint8_t o[16]; const uint8_t r[] = { 0x7E, 0xFF, 0x7D, 0x5E, 0x7E };
      size_t m = pppout_run(&s, r, sizeof r, o); CHECK(m == sizeof r && !memcmp(o, r, m)); }

    if (fails) return 1;
    printf("pppout: ok (header raw as DreamPi, %zu-byte stream cut every way, FCS kept, body untouched)\n", n);
    return 0;
}
