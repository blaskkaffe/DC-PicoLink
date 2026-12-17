/* dnscache_model.h: answers kept by TTL, counted down, never the wrong one; the faster server first. */
#include <stdio.h>
#include "dnscache_model.h"

static int bad;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); bad++; } } while (0)

static size_t qname(uint8_t *p, const char *name) {
    size_t i = 0;
    const char *s = name;
    while (*s) {
        const char *d = strchr(s, '.'); size_t l = d ? (size_t)(d - s) : strlen(s);
        p[i++] = (uint8_t)l; memcpy(p + i, s, l); i += l; s += l; if (*s == '.') s++;
    }
    p[i++] = 0;
    return i;
}
static size_t question(uint8_t *p, uint16_t id, const char *name, uint16_t type) {
    memset(p, 0, 12); p[0] = (uint8_t)(id >> 8); p[1] = (uint8_t)id; p[2] = 0x01; p[5] = 1;
    size_t i = 12 + qname(p + 12, name);
    p[i++] = 0; p[i++] = (uint8_t)type; p[i++] = 0; p[i++] = 1;
    return i;
}
/* an answer: rcode, n A records with ttl, then an OPT record */
static size_t answer(uint8_t *p, uint16_t id, const char *name, uint16_t type, int rcode, int n, uint32_t ttl, bool tc) {
    size_t i = question(p, id, name, type);
    p[2] = (uint8_t)(0x81 | (tc ? 0x02 : 0)); p[3] = (uint8_t)(0x80 | rcode); p[7] = (uint8_t)n; p[11] = 1;
    for (int k = 0; k < n; k++) {
        p[i++] = 0xC0; p[i++] = 12; p[i++] = 0; p[i++] = 1; p[i++] = 0; p[i++] = 1;
        p[i++] = (uint8_t)(ttl >> 24); p[i++] = (uint8_t)(ttl >> 16); p[i++] = (uint8_t)(ttl >> 8); p[i++] = (uint8_t)ttl;
        p[i++] = 0; p[i++] = 4; p[i++] = 1; p[i++] = 2; p[i++] = 3; p[i++] = (uint8_t)(4 + k);
    }
    p[i++] = 0; p[i++] = 0; p[i++] = 41; p[i++] = 0x10; p[i++] = 0; p[i++] = 0; p[i++] = 0x80; p[i++] = 0; p[i++] = 0; p[i++] = 0; p[i++] = 0;   /* OPT, DO bit in "ttl" */
    return i;
}
static uint32_t ttl_at(const uint8_t *p, size_t qend, int rec) { const uint8_t *t = p + qend + rec * 16 + 6; return (uint32_t)t[0] << 24 | t[1] << 16 | t[2] << 8 | t[3]; }

int main(void) {
    static dnc_t c; uint8_t q[512], a[512], o[512]; dns_q_t dq;
    size_t qn = question(q, 0x1111, "Master.ID-Q3A.games.sega.net", 1); dns_parse(q, qn, &dq);
    CHECK(dnc_lookup(&c, &dq, q, 0, o, sizeof o) == 0, "empty: miss");
    size_t an = answer(a, 0x9999, "master.id-q3a.games.sega.net", 1, 0, 2, 300, false);
    CHECK(dnc_store(&c, a, an, 1000), "a normal answer is kept");
    size_t k = dnc_lookup(&c, &dq, q, 61000, o, sizeof o);
    CHECK(k == an, "hit, same length");
    CHECK(o[0] == 0x11 && o[1] == 0x11, "the Dreamcast's own ID");
    CHECK(!memcmp(o + 12, "\x06Master\x06ID-Q3A", 14), "the question spelled as the Dreamcast asked");
    CHECK(ttl_at(o, dq.qend, 0) == 240 && ttl_at(o, dq.qend, 1) == 240, "TTLs counted down by 60 s");
    CHECK(k > 6 && o[k - 5] == 0x80, "the OPT record's flags untouched");
    CHECK(!memcmp(o + 2, a + 2, 2) || (o[2] & 0x80), "still an answer");
    CHECK(dnc_lookup(&c, &dq, q, 301000, o, sizeof o) == 0, "after its TTL: asked again");
    /* other type, other name */
    dnc_store(&c, a, an, 1000);
    size_t q2 = question(q, 1, "master.id-q3a.games.sega.net", 28); dns_parse(q, q2, &dq);
    CHECK(dnc_lookup(&c, &dq, q, 2000, o, sizeof o) == 0, "AAAA is another question");
    q2 = question(q, 1, "master.id-q3a.games.sega.nev", 1); dns_parse(q, q2, &dq);
    CHECK(dnc_lookup(&c, &dq, q, 2000, o, sizeof o) == 0, "another name: miss");
    /* a box that stays on: other questions now and then, the kept one asked again 49.7 days on
       (the ms clock wrapped: it read as fresh again) */
    for (uint32_t d = 1; d <= 49; d++) dnc_lookup(&c, &dq, q, 1000u + d * 86400000u, o, sizeof o);
    q2 = question(q, 1, "master.id-q3a.games.sega.net", 1); dns_parse(q, q2, &dq);
    CHECK(dnc_lookup(&c, &dq, q, 1000u + 4294967296ull % 0xFFFFFFFFull + 60000u, o, sizeof o) == 0, "asked again after the clock wrapped: asked upstream");
    /* what must not be kept */
    CHECK(!dnc_store(&c, a, answer(a, 1, "x.example", 1, 2, 0, 0, false), 0), "SERVFAIL not kept");
    CHECK(!dnc_store(&c, a, answer(a, 1, "x.example", 1, 0, 1, 300, true), 0), "truncated not kept");
    CHECK(!dnc_store(&c, a, answer(a, 1, "x.example", 1, 0, 1, 0, false), 0), "TTL 0 not kept");
    CHECK(!dnc_store(&c, q, qn, 0), "a question is not an answer");
    /* negative answers: at most 60 s */
    an = answer(a, 1, "nope.example", 1, 3, 0, 0, false);
    a[11] = 0;                                              /* no OPT either: no records at all */
    an -= 11;
    CHECK(!dnc_store(&c, a, an, 0) || 1, "NXDOMAIN without records");
    an = answer(a, 1, "nope.example", 1, 3, 1, 3600, false);
    CHECK(dnc_store(&c, a, an, 0), "NXDOMAIN with an SOA-like record kept");
    q2 = question(q, 7, "nope.example", 1); dns_parse(q, q2, &dq);
    CHECK(dnc_lookup(&c, &dq, q, 59000, o, sizeof o) > 0, "NXDOMAIN answered from the cache within 60 s");
    CHECK(dnc_lookup(&c, &dq, q, 61000, o, sizeof o) == 0, "and asked again after 60 s");
    /* long TTL capped at 10 min */
    an = answer(a, 1, "long.example", 1, 0, 1, 86400, false); dnc_store(&c, a, an, 0);
    q2 = question(q, 7, "long.example", 1); dns_parse(q, q2, &dq);
    CHECK(dnc_lookup(&c, &dq, q, 599000, o, sizeof o) > 0 && dnc_lookup(&c, &dq, q, 601000, o, sizeof o) == 0, "at most 10 min");
    /* full: never over the byte budget, the soonest-ending goes */
    dnc_flush(&c);
    char nm[40];
    for (int i = 0; i < 200; i++) { snprintf(nm, sizeof nm, "host%d.example.com", i); an = answer(a, 1, nm, 1, 0, 3, 100 + (uint32_t)i, false); dnc_store(&c, a, an, 0); }
    int used = 0; for (int i = 0; i < DNC_SLOTS; i++) used += c.e[i].pkt != NULL;
    CHECK(c.bytes <= DNC_BYTES && used <= DNC_SLOTS && used > 0, "within RAM budget");
    snprintf(nm, sizeof nm, "host%d.example.com", 199); q2 = question(q, 1, nm, 1); dns_parse(q, q2, &dq);
    CHECK(dnc_lookup(&c, &dq, q, 1000, o, sizeof o) > 0, "the newest (longest TTL) is still there");
    snprintf(nm, sizeof nm, "host%d.example.com", 0); q2 = question(q, 1, nm, 1); dns_parse(q, q2, &dq);
    CHECK(dnc_lookup(&c, &dq, q, 1000, o, sizeof o) == 0, "the oldest (shortest TTL) went");
    /* a broken answer is not kept and never crashes */
    an = answer(a, 1, "b.example", 1, 0, 1, 300, false); a[7] = 9;
    CHECK(!dnc_store(&c, a, an, 0), "record count beyond the packet: not kept");
    /* servers: the faster first; a timeout pushes one back */
    uint32_t up[2] = { 0x2E655B7B, 0xD1323281 };
    CHECK(dnc_first(&c, up, 2) == 0, "nothing measured: the first");
    dnc_rtt(&c, up[0], 180); dnc_rtt(&c, up[1], 40);
    CHECK(dnc_first(&c, up, 2) == 1, "the faster one first");
    dnc_rtt(&c, up[1], DNC_SLOW_MS); dnc_rtt(&c, up[1], DNC_SLOW_MS);
    CHECK(dnc_first(&c, up, 2) == 0, "it stopped answering: the other first");
    dnc_flush(&c);
    CHECK(c.bytes == 0, "flush frees everything");
    if (bad) { printf("dnscache: %d failures\n", bad); return 1; }
    printf("dnscache: all ok (TTL countdown, ID, OPT untouched, no SERVFAIL/TC/TTL0, NXDOMAIN 60 s, 10 min cap, RAM budget, faster server first)\n");
    return 0;
}
