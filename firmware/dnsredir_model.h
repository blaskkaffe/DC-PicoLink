/*
 * Every DNS question from the Dreamcast is answered by this box, whatever DNS server the Dreamcast
 * has saved (DreamPi BBA Link: iptables -t nat PREROUTING -i <link> --dport 53 -j DNAT --to the Pi).
 * A saved 8.8.8.8 or a long-dead ISP server would otherwise skip the revival redirects and DCNow!'s
 * game detection (both come from the questions the box sees).
 *
 * From the Dreamcast (dnr_in): UDP to port 53 of any address but the box's becomes UDP to the box;
 * the asker's address, port and the question's ID remember the server it asked.
 * To the Dreamcast (dnr_out): the box's answer from port 53 to a remembered asker leaves with the
 * server's address as its source, so the Dreamcast sees the answer from where it asked.
 * TCP questions are left alone (this box's DNS answers UDP; a Dreamcast asks over UDP).
 * The table is written by the receiving side and read by the sending side (different tasks): an
 * entry's key (dc) is written last and cleared first, so a half-written entry never matches.
 * Packets: an IPv4 header at ip, n bytes. Addresses in host order.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define DNR_SLOTS  16

typedef struct {
    volatile uint32_t dc;                 /* the asker (0 = free) */
    uint32_t srv, ms;                     /* ms: when asked (the oldest entry is reused first) */
    uint16_t port, id;
} dnr_ent_t;

typedef struct {
    volatile bool on;
    dnr_ent_t e[DNR_SLOTS];
    uint32_t redirected, answered;        /* questions sent to the box, answers given the server's address */
    volatile uint32_t last_srv;           /* the last server the Dreamcast asked (for the log) */
} dnr_t;

static inline uint32_t dnr__get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline void dnr__put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* one's-complement checksum field c: the 32-bit value a became b (RFC 1624) */
static inline void dnr__adj(uint8_t *c, uint32_t a, uint32_t b) {
    uint32_t s = (uint16_t)~(uint16_t)(c[0] << 8 | c[1]);
    s += (uint16_t)~(uint16_t)(a >> 16); s += (uint16_t)~(uint16_t)a; s += b >> 16; s += b & 0xFFFF;
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    uint16_t r = (uint16_t)~s;
    c[0] = (uint8_t)(r >> 8); c[1] = (uint8_t)r;
}

/* the UDP header of an unfragmented IPv4 packet with at least `pay` payload bytes, or NULL */
static inline uint8_t *dnr__udp(uint8_t *ip, size_t n, size_t pay) {
    if (n < 20 || (ip[0] >> 4) != 4 || ip[9] != 17) return NULL;
    size_t ihl = (size_t)(ip[0] & 15) * 4;
    if (ihl < 20 || (ip[6] & 0x3F) || ip[7]) return NULL;           /* MF or an offset: a fragment */
    if (n < ihl + 8 + pay) return NULL;
    return ip + ihl;
}

/* sets the address at off (12 source, 16 destination) to v, fixing the IP and UDP checksums */
static inline void dnr__set(uint8_t *ip, uint8_t *u, int off, uint32_t v) {
    uint32_t old = dnr__get32(ip + off);
    dnr__put32(ip + off, v);
    dnr__adj(ip + 10, old, v);
    if (u[6] | u[7]) {                                               /* 0 = no UDP checksum: stays 0 */
        dnr__adj(u + 6, old, v);
        if (!(u[6] | u[7])) u[6] = u[7] = 0xFF;
    }
}

/* from the Dreamcast. box: the address this box's DNS listens on for this interface. true = changed */
static inline bool dnr_in(dnr_t *t, uint8_t *ip, size_t n, uint32_t box, uint32_t now_ms) {
    if (!t || !t->on || !box) return false;
    uint8_t *u = dnr__udp(ip, n, 12);
    if (!u || (u[2] << 8 | u[3]) != 53) return false;
    uint32_t dst = dnr__get32(ip + 16), src = dnr__get32(ip + 12);
    if (u[8 + 2] & 0x80 || !src) return false;                       /* QR set: an answer, not a question */
    uint16_t port = (uint16_t)(u[0] << 8 | u[1]), id = (uint16_t)(u[8] << 8 | u[9]);
    if (dst == box) {                                                /* asked the box itself: its answer keeps the box's address */
        for (int i = 0; i < DNR_SLOTS; i++) if (t->e[i].dc == src && t->e[i].port == port && t->e[i].id == id) t->e[i].dc = 0;
        return false;
    }
    if (dst == 0xFFFFFFFFu || (dst >> 28) == 0xE) return false;
    int slot = -1; uint32_t oldest = 0;
    for (int i = 0; i < DNR_SLOTS; i++) {
        dnr_ent_t *e = &t->e[i];
        if (e->dc == src && e->port == port && e->id == id) { slot = i; break; }
        uint32_t age = e->dc ? now_ms - e->ms : 0xFFFFFFFFu;
        if (age >= oldest) { oldest = age; slot = i; }                 /* free (age max) or the oldest */
    }
    dnr_ent_t *e = &t->e[slot];
    e->dc = 0;
    e->srv = dst; e->ms = now_ms; e->port = port; e->id = id;
    e->dc = src;
    dnr__set(ip, u, 16, box);
    t->redirected++;
    t->last_srv = dst;
    return true;
}

/* to the Dreamcast: the box's answer gets the asked server's address back. true = changed.
   No age check: the box answers only questions it got, and a question to the box itself clears
   the entry it would match, so a match is always the redirected question's answer. */
static inline bool dnr_out(dnr_t *t, uint8_t *ip, size_t n, uint32_t box) {
    if (!t || !box) return false;                                    /* switched off: answers still in flight are fixed */
    uint8_t *u = dnr__udp(ip, n, 12);
    if (!u || (u[0] << 8 | u[1]) != 53 || dnr__get32(ip + 12) != box) return false;
    uint32_t dst = dnr__get32(ip + 16);
    uint16_t port = (uint16_t)(u[2] << 8 | u[3]), id = (uint16_t)(u[8] << 8 | u[9]);
    for (int i = 0; i < DNR_SLOTS; i++) {
        dnr_ent_t *e = &t->e[i];
        if (e->dc != dst || e->port != port || e->id != id) continue;
        uint32_t srv = e->srv;
        if (e->dc != dst) return false;                              /* rewritten meanwhile */
        dnr__set(ip, u, 12, srv);
        t->answered++;
        return true;
    }
    return false;
}
