/* dnsredir_model.h: every DNS question from the Dreamcast answered by this box (DreamPi BBA Link's DNAT) */
#include <stdio.h>
#include <assert.h>
#include "ipfilter_model.h"

static int checks;
#define CHECK(x) do { assert(x); checks++; } while (0)

static uint16_t sum16(const uint8_t *p, size_t n, uint32_t s) {
    for (size_t i = 0; i + 1 < n; i += 2) s += (uint32_t)(p[i] << 8 | p[i + 1]);
    if (n & 1) s += (uint32_t)p[n - 1] << 8;
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)s;
}
/* both checksums valid? */
static bool sums_ok(const uint8_t *ip) {
    size_t ihl = (size_t)(ip[0] & 15) * 4, tot = (size_t)(ip[2] << 8 | ip[3]);
    if (sum16(ip, ihl, 0) != 0xFFFF) return false;
    const uint8_t *u = ip + ihl;
    if (!(u[6] | u[7])) return true;
    uint32_t ps = 0;
    for (int i = 12; i < 20; i += 2) ps += (uint32_t)(ip[i] << 8 | ip[i + 1]);
    ps += 17 + (uint32_t)(tot - ihl);
    return sum16(u, tot - ihl, ps) == 0xFFFF;
}
/* a UDP packet src:sp -> dst:dp, DNS header with id and flags, then a small question */
static size_t mk(uint8_t *ip, uint32_t src, uint16_t sp, uint32_t dst, uint16_t dp, uint16_t id, uint8_t flags, bool udp_sum) {
    static const uint8_t q[] = { 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0, 0, 1, 0, 1 };
    size_t pay = 12 + sizeof q, tot = 20 + 8 + pay;
    memset(ip, 0, tot);
    ip[0] = 0x45; ip[2] = (uint8_t)(tot >> 8); ip[3] = (uint8_t)tot; ip[8] = 64; ip[9] = 17;
    ipf__put32(ip + 12, src); ipf__put32(ip + 16, dst);
    uint8_t *u = ip + 20;
    u[0] = (uint8_t)(sp >> 8); u[1] = (uint8_t)sp; u[2] = (uint8_t)(dp >> 8); u[3] = (uint8_t)dp;
    u[4] = (uint8_t)((8 + pay) >> 8); u[5] = (uint8_t)(8 + pay);
    u[8] = (uint8_t)(id >> 8); u[9] = (uint8_t)id; u[10] = flags; u[13] = 1;
    memcpy(u + 20, q, sizeof q);
    if (udp_sum) ipf__fix_sums(ip, 20, u, 8 + pay, 6);
    else { uint16_t c = ipf__sum(ip, 20); ip[10] = (uint8_t)(c >> 8); ip[11] = (uint8_t)c; }
    return tot;
}

int main(void) {
    const uint32_t box = 0xC0A86201u, dc = 0xC0A86214u, google = 0x08080808u, router = 0xC0A80001u;
    static dnr_t t;
    uint8_t p[128];
    size_t n;

    /* off: nothing changes */
    n = mk(p, dc, 1024, google, 53, 0x1234, 0x01, true);
    CHECK(!dnr_in(&t, p, n, box, 1000) && ipf__get32(p + 16) == google);
    t.on = true;
    CHECK(!dnr_in(&t, p, n, 0, 1000));                                       /* box address not known yet */

    /* a question to 8.8.8.8 goes to the box; the answer comes back from 8.8.8.8 */
    CHECK(dnr_in(&t, p, n, box, 1000) && ipf__get32(p + 16) == box && sums_ok(p) && t.redirected == 1 && t.last_srv == google);
    n = mk(p, box, 53, dc, 1024, 0x1234, 0x81, true);
    CHECK(dnr_out(&t, p, n, box) && ipf__get32(p + 12) == google && sums_ok(p) && t.answered == 1);
    n = mk(p, box, 53, dc, 1024, 0x1234, 0x81, true);
    CHECK(dnr_out(&t, p, n, box));                                           /* a repeated answer still matches */
    n = mk(p, box, 53, dc, 1024, 0x9999, 0x81, true);
    CHECK(!dnr_out(&t, p, n, box) && ipf__get32(p + 12) == box);              /* another ID: not ours */
    n = mk(p, box, 53, dc, 1025, 0x1234, 0x81, true);
    CHECK(!dnr_out(&t, p, n, box));                                          /* another port */

    /* the same port asks two servers: each answer gets its own server */
    n = mk(p, dc, 2000, google, 53, 1, 0x01, true); CHECK(dnr_in(&t, p, n, box, 2000));
    n = mk(p, dc, 2000, router, 53, 2, 0x01, true); CHECK(dnr_in(&t, p, n, box, 2001));
    n = mk(p, box, 53, dc, 2000, 2, 0x81, true); CHECK(dnr_out(&t, p, n, box) && ipf__get32(p + 12) == router && sums_ok(p));
    n = mk(p, box, 53, dc, 2000, 1, 0x81, true); CHECK(dnr_out(&t, p, n, box) && ipf__get32(p + 12) == google && sums_ok(p));

    /* asked the box itself: untouched both ways, and an old entry with the same key is gone */
    n = mk(p, dc, 2000, box, 53, 1, 0x01, true); CHECK(!dnr_in(&t, p, n, box, 3000));
    n = mk(p, box, 53, dc, 2000, 1, 0x81, true); CHECK(!dnr_out(&t, p, n, box) && ipf__get32(p + 12) == box);

    /* not questions to redirect */
    n = mk(p, dc, 3000, google, 53, 7, 0x81, true); CHECK(!dnr_in(&t, p, n, box, 3000));       /* QR set */
    n = mk(p, dc, 3000, 0xFFFFFFFFu, 53, 7, 0x01, true); CHECK(!dnr_in(&t, p, n, box, 3000));   /* broadcast */
    n = mk(p, dc, 3000, 0xE00000FBu, 53, 7, 0x01, true); CHECK(!dnr_in(&t, p, n, box, 3000));   /* multicast */
    n = mk(p, dc, 3000, google, 54, 7, 0x01, true); CHECK(!dnr_in(&t, p, n, box, 3000));        /* not port 53 */
    n = mk(p, 0, 68, google, 53, 7, 0x01, true); CHECK(!dnr_in(&t, p, n, box, 3000));            /* no source */
    n = mk(p, dc, 3000, google, 53, 7, 0x01, true); p[6] = 0x20; CHECK(!dnr_in(&t, p, n, box, 3000));   /* first fragment of several */
    n = mk(p, dc, 3000, google, 53, 7, 0x01, true); p[9] = 6; CHECK(!dnr_in(&t, p, n, box, 3000));     /* TCP */
    n = mk(p, dc, 3000, google, 53, 7, 0x01, true); CHECK(!dnr_in(&t, p, 20 + 8 + 11, box, 3000));      /* too short for a DNS header */
    n = mk(p, google, 53, dc, 3000, 7, 0x81, true); CHECK(!dnr_out(&t, p, n, box));                     /* a real server's answer */

    /* no UDP checksum: stays none */
    n = mk(p, dc, 4000, google, 53, 9, 0x01, false);
    CHECK(dnr_in(&t, p, n, box, 4000) && p[26] == 0 && p[27] == 0 && sums_ok(p));
    n = mk(p, box, 53, dc, 4000, 9, 0x81, false);
    CHECK(dnr_out(&t, p, n, box) && p[26] == 0 && p[27] == 0 && sums_ok(p) && ipf__get32(p + 12) == google);

    /* the table: more askers than slots, the oldest goes; the newest still answers right */
    for (int i = 0; i < DNR_SLOTS + 4; i++) { n = mk(p, dc, (uint16_t)(5000 + i), google + (uint32_t)i, 53, 1, 0x01, true); CHECK(dnr_in(&t, p, n, box, 5000u + (uint32_t)i)); }
    n = mk(p, box, 53, dc, 5000, 1, 0x81, true); CHECK(!dnr_out(&t, p, n, box));
    n = mk(p, box, 53, dc, (uint16_t)(5000 + DNR_SLOTS + 3), 1, 0x81, true);
    CHECK(dnr_out(&t, p, n, box) && ipf__get32(p + 12) == google + DNR_SLOTS + 3);
    /* the same question asked again reuses its slot */
    uint32_t r0 = t.redirected;
    n = mk(p, dc, 7000, router, 53, 5, 0x01, true); CHECK(dnr_in(&t, p, n, box, 9000));
    n = mk(p, dc, 7000, router, 53, 5, 0x01, true); CHECK(dnr_in(&t, p, n, box, 9001));
    int k = 0; for (int i = 0; i < DNR_SLOTS; i++) if (t.e[i].dc == dc && t.e[i].port == 7000) k++;
    CHECK(k == 1 && t.redirected == r0 + 2);

    /* switched off later: answers already in flight still get their server's address */
    t.on = false;
    n = mk(p, dc, 7100, google, 53, 6, 0x01, true); CHECK(!dnr_in(&t, p, n, box, 9100));
    n = mk(p, box, 53, dc, 7000, 5, 0x81, true); CHECK(dnr_out(&t, p, n, box) && ipf__get32(p + 12) == router);
    t.on = true;

    /* through the filter (ipf_packet / ipf_to_dc), as the box uses it; TTL still set */
    ipf_t in = { .dnr = &t, .dns_box = box }, out = { .dnr = &t, .dns_box = box };
    n = mk(p, dc, 8000, google, 53, 0x4444, 0x01, true);
    CHECK(ipf_packet(&in, p, n, 10000) && ipf__get32(p + 16) == box && p[8] == IPF_TTL_OUT && sums_ok(p));
    n = mk(p, box, 53, dc, 8000, 0x4444, 0x81, true);
    ipf_to_dc(&out, p, n);
    CHECK(ipf__get32(p + 12) == google && sums_ok(p));
    ipf_t none = { 0 };                                                      /* no table: as before */
    n = mk(p, dc, 8001, google, 53, 1, 0x01, true);
    CHECK(ipf_packet(&none, p, n, 10000) && ipf__get32(p + 16) == google);

    printf("%d checks ok\n", checks);
    return 0;
}
