/*
 * The ESP32's DNS server (dnsd.c): a small answer cache and the faster upstream first.
 *
 * Every question from the Dreamcast used to go upstream, and the second server was only asked
 * after 1.5 s without an answer. Over TCP (a router that catches port 53) each question is a
 * new connection, asked one at a time. Now:
 *   - answers are kept as long as their TTL says (at most DNC_MAX_TTL), name-errors and
 *     "no such record" for DNC_NEG_TTL; a repeated question is answered at once, with the
 *     TTLs counted down and the Dreamcast's own ID. Truncated answers, server failures and
 *     answers with a TTL of 0 are never kept.
 *   - the upstream servers' answer times are measured (smoothed); the fastest is asked first.
 *     A server that did not answer counts as DNC_SLOW_MS.
 * RAM: at most DNC_SLOTS answers and DNC_BYTES bytes of them (malloc per answer).
 * Host-compilable: tests/test_dnscache.c.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "dns_model.h"

#define DNC_SLOTS    32
#define DNC_BYTES    6144u
#define DNC_MAX_TTL  600u       /* s */
#define DNC_NEG_TTL  60u        /* s, NXDOMAIN / no data */
#define DNC_PKT_MAX  512u
#define DNC_SRV      8
#define DNC_SLOW_MS  1500u

typedef struct {
    uint8_t *pkt; uint16_t len, qtype;
    uint32_t hash, born_ms, ttl_s;
} dnc_ent_t;

typedef struct {
    dnc_ent_t e[DNC_SLOTS];
    uint32_t bytes;
    uint32_t hits, misses, stored;
    struct { uint32_t ip, srtt; uint8_t n; } srv[DNC_SRV];
} dnc_t;

static inline uint32_t dnc__hash(const char *name, uint16_t qtype) {
    uint32_t h = 2166136261u ^ qtype;
    for (const char *c = name; *c; c++) { h ^= (uint8_t)*c; h *= 16777619u; }
    return h;
}

static inline void dnc_drop(dnc_t *c, int i) {
    if (!c->e[i].pkt) return;
    c->bytes -= c->e[i].len;
    free(c->e[i].pkt);
    memset(&c->e[i], 0, sizeof c->e[i]);
}
static inline void dnc_flush(dnc_t *c) { for (int i = 0; i < DNC_SLOTS; i++) dnc_drop(c, i); }

static inline bool dnc__live(const dnc_ent_t *e, uint32_t now) { return e->pkt && now - e->born_ms < e->ttl_s * 1000u; }

/* skip a (possibly compressed) name; 0 = broken */
static inline size_t dnc__name(const uint8_t *p, size_t n, size_t i) {
    for (int g = 0; g < 128; g++) {
        if (i >= n) return 0;
        uint8_t l = p[i];
        if (l == 0) return i + 1;
        if ((l & 0xC0) == 0xC0) return i + 2 <= n ? i + 2 : 0;
        if (l & 0xC0) return 0;
        i += 1u + l;
    }
    return 0;
}

/* walk the records after the question: fn(rec_type, ttl_ptr) for each; false = malformed */
static inline bool dnc__walk(uint8_t *p, size_t n, size_t qend, uint32_t *min_ttl, uint32_t sub) {
    unsigned rrs = (unsigned)(p[6] << 8 | p[7]) + (unsigned)(p[8] << 8 | p[9]) + (unsigned)(p[10] << 8 | p[11]);
    size_t i = qend;
    for (unsigned r = 0; r < rrs; r++) {
        i = dnc__name(p, n, i);
        if (!i || i + 10 > n) return false;
        uint16_t type = (uint16_t)(p[i] << 8 | p[i + 1]);
        uint16_t rdl = (uint16_t)(p[i + 8] << 8 | p[i + 9]);
        if (type != 41) {                                    /* OPT: its "TTL" is flags */
            uint8_t *t = p + i + 4;
            uint32_t ttl = (uint32_t)t[0] << 24 | (uint32_t)t[1] << 16 | (uint32_t)t[2] << 8 | t[3];
            if (min_ttl && ttl < *min_ttl) *min_ttl = ttl;
            if (sub) { ttl = ttl > sub ? ttl - sub : 0; t[0] = (uint8_t)(ttl >> 24); t[1] = (uint8_t)(ttl >> 16); t[2] = (uint8_t)(ttl >> 8); t[3] = (uint8_t)ttl; }
        }
        i += 10u + rdl;
        if (i > n) return false;
    }
    return true;
}

/* the question of an answer packet (dns_parse takes questions only) */
static inline bool dnc__question(const uint8_t *p, size_t n, dns_q_t *q) {
    if (n < 12 + 5 || n > DNC_PKT_MAX) return false;
    static uint8_t h[DNC_PKT_MAX];                           /* static: one DNS task (its stack is small) */
    memcpy(h, p, n);
    h[2] &= 0x7F;                                            /* QR off */
    return dns_parse(h, n, q);
}

/* a question from the Dreamcast (req: its packet): the kept answer into out (its ID, its question
   spelled as asked, TTLs counted down); 0 = ask upstream */
static inline size_t dnc_lookup(dnc_t *c, const dns_q_t *q, const uint8_t *req, uint32_t now_ms, uint8_t *out, size_t cap) {
    /* every question sweeps out every ended answer: one looked for only after 49.7 days (the 32-bit
       ms clock wraps) read as fresh again, on a box that stays on (constant USB power, 2026-12-17) */
    for (int i = 0; i < DNC_SLOTS; i++) if (c->e[i].pkt && !dnc__live(&c->e[i], now_ms)) dnc_drop(c, i);
    uint32_t h = dnc__hash(q->name, q->qtype);
    for (int i = 0; i < DNC_SLOTS; i++) {
        dnc_ent_t *e = &c->e[i];
        if (!e->pkt || e->hash != h || e->qtype != q->qtype) continue;
        if (!dnc__live(e, now_ms)) { dnc_drop(c, i); continue; }
        static dns_q_t k;
        if (!dnc__question(e->pkt, e->len, &k) || strcmp(k.name, q->name) || k.qclass != q->qclass) continue;
        if (e->len > cap) continue;
        memcpy(out, e->pkt, e->len);
        out[0] = (uint8_t)(q->id >> 8); out[1] = (uint8_t)q->id;
        if (k.qend == q->qend) memcpy(out + 12, req + 12, q->qend - 12);   /* the question as asked (letter case) */
        out[2] = (uint8_t)((out[2] & ~0x01) | ((q->flags >> 8) & 0x01));   /* RD as asked */
        dnc__walk(out, e->len, k.qend, NULL, (now_ms - e->born_ms) / 1000u);
        c->hits++;
        return e->len;
    }
    c->misses++;
    return 0;
}

/* an answer from upstream (the ID does not matter); kept if it may be */
static inline bool dnc_store(dnc_t *c, const uint8_t *p, size_t n, uint32_t now_ms) {
    if (n < 12 || n > DNC_PKT_MAX || !(p[2] & 0x80) || (p[2] & 0x02)) return false;   /* an answer, not truncated */
    unsigned rcode = p[3] & 15;
    if (rcode != 0 && rcode != 3) return false;              /* only NOERROR and NXDOMAIN */
    static dns_q_t q;
    if (!dnc__question(p, n, &q)) return false;
    static uint8_t tmp[DNC_PKT_MAX];
    memcpy(tmp, p, n);
    uint32_t ttl = 0xFFFFFFFFu;
    if (!dnc__walk(tmp, n, q.qend, &ttl, 0)) return false;
    unsigned an = (unsigned)(p[6] << 8 | p[7]);
    if (rcode == 3 || an == 0) ttl = ttl < DNC_NEG_TTL ? ttl : DNC_NEG_TTL;   /* the SOA's TTL, at most 60 s */
    if (ttl > DNC_MAX_TTL) ttl = DNC_MAX_TTL;
    if (ttl == 0) return false;
    uint32_t h = dnc__hash(q.name, q.qtype);
    int slot = -1;
    for (int i = 0; i < DNC_SLOTS; i++) {                    /* the same question again: replace */
        if (c->e[i].pkt && c->e[i].hash == h && c->e[i].qtype == q.qtype) { dnc_drop(c, i); slot = i; break; }
    }
    for (int i = 0; i < DNC_SLOTS; i++) if (c->e[i].pkt && !dnc__live(&c->e[i], now_ms)) dnc_drop(c, i);
    if (slot < 0) for (int i = 0; i < DNC_SLOTS; i++) if (!c->e[i].pkt) { slot = i; break; }
    while (c->bytes + n > DNC_BYTES || slot < 0) {           /* room: drop the one that ends soonest */
        int best = -1; uint32_t left = 0xFFFFFFFFu;
        for (int i = 0; i < DNC_SLOTS; i++) {
            if (!c->e[i].pkt) continue;
            uint32_t l = c->e[i].ttl_s * 1000u - (now_ms - c->e[i].born_ms);
            if (l < left) { left = l; best = i; }
        }
        if (best < 0) return false;
        dnc_drop(c, best);
        if (slot < 0) slot = best;
    }
    uint8_t *m = malloc(n);
    if (!m) return false;
    memcpy(m, p, n);
    c->e[slot] = (dnc_ent_t){ .pkt = m, .len = (uint16_t)n, .qtype = q.qtype, .hash = h, .born_ms = now_ms, .ttl_s = ttl };
    c->bytes += (uint32_t)n;
    c->stored++;
    return true;
}

/* ---- the faster server first ---- */
static inline void dnc_rtt(dnc_t *c, uint32_t ip, uint32_t ms) {
    int f = -1;
    for (int i = 0; i < DNC_SRV; i++) if (c->srv[i].ip == ip) { f = i; break; }
    if (f < 0) for (int i = 0; i < DNC_SRV; i++) if (!c->srv[i].ip) { f = i; break; }
    if (f < 0) f = 0;
    if (c->srv[f].ip != ip) { c->srv[f].ip = ip; c->srv[f].srtt = ms; c->srv[f].n = 1; return; }
    c->srv[f].srtt = (c->srv[f].srtt * 3 + ms) / 4;          /* smoothed: one slow answer does not flip the order */
    if (c->srv[f].n < 255) c->srv[f].n++;
}
static inline uint32_t dnc_srtt(const dnc_t *c, uint32_t ip) {
    for (int i = 0; i < DNC_SRV; i++) if (c->srv[i].ip == ip) return c->srv[i].srtt;
    return 0;                                                /* never asked: try it */
}
/* which of up[0..n) to ask first: an offset for dns_upstream()'s try number */
static inline int dnc_first(const dnc_t *c, const uint32_t *up, int n) {
    int best = 0;
    for (int i = 1; i < n; i++) if (dnc_srtt(c, up[i]) < dnc_srtt(c, up[best])) best = i;
    return best;
}
