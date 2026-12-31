/*
 * DCNet for a Dreamcast on Ethernet (a Broadband Adapter in the wired port, W5500 games and programs
 * on the cable), the way Flycast does it for its Broadband Adapter (core/network/dcnet.cpp): one TCP
 * connection to the closest access point, port 7655, carrying whole Ethernet frames. DCNet is the
 * network then: its DHCP gives the address, its gateway and DNS answer. Modem and serial calls go to
 * the same access points as PPP (dcnet_model.h).
 *
 * Wire: [length, 2 bytes, little-endian][frame without FCS, up to 1514 bytes]; the first "frame" is
 * the 6 bytes "DCNET" 0x01.
 *
 * Which network a program gets is decided when it asks for an address (DHCP), as a call decides when
 * it dials: a game that runs keeps its network when the switch on the page changes. A program with a
 * fixed address never asks, and its address means nothing on DCNet: it stays on this box's network.
 * Frames for this box (its MAC, or 192.168.98.1 whatever the Dreamcast's address is) always stay
 * here, so openMenu and dccheck reach the box with DCNet chosen too.
 *
 * The ESP32 side is esp32/main/dcnet.c. Host-compilable (tests/test_dcneteth.c).
 */
#ifndef DCNETETH_MODEL_H
#define DCNETETH_MODEL_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

#define DCNE_PORT 7655
#define DCNE_MAX  1514u
#define DCNE_MIN  14u

/* ---- the stream ---- */
static inline size_t dcne_hello(uint8_t b[8]) { static const uint8_t h[8] = { 6, 0, 'D', 'C', 'N', 'E', 'T', 1 }; memcpy(b, h, 8); return 8; }

typedef struct { uint32_t have; uint8_t buf[2 + DCNE_MAX]; } dcne_rd_t;
/* takes bytes from *p / *n; > 0: a frame of that length is in r->buf + 2 (call again for the rest),
   0: more bytes needed, -1: a length no Ethernet frame has (the stream is broken: close it) */
static inline int dcne_read(dcne_rd_t *r, const uint8_t **p, size_t *n) {
    while (*n) {
        size_t want = 2;
        if (r->have >= 2) want = 2u + r->buf[0] + 256u * r->buf[1];
        if (want > sizeof r->buf) return -1;
        size_t k = want - r->have; if (k > *n) k = *n;
        memcpy(r->buf + r->have, *p, k); r->have += (uint32_t)k; *p += k; *n -= k;
        if (r->have < 2) continue;
        size_t len = r->buf[0] + 256u * r->buf[1];
        if (len > DCNE_MAX) return -1;
        if (r->have < 2 + len) continue;
        r->have = 0;
        if (len >= DCNE_MIN) return (int)len;          /* shorter: no Ethernet frame, left out */
    }
    return 0;
}

/* frames on their way to DCNet, with their length in front; a power of two. One writer and one
   reader may run at the same time (dcne_q_reset: neither) */
typedef struct { uint8_t *b; uint32_t cap; volatile uint32_t head, tail; } dcne_q_t;
static inline void dcne_q_reset(dcne_q_t *q) { q->head = q->tail = 0; }
static inline uint32_t dcne_q_used(const dcne_q_t *q) { return __atomic_load_n(&q->head, __ATOMIC_ACQUIRE) - __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE); }
/* a whole frame or nothing (a full line drops, as Ethernet does) */
static inline bool dcne_q_put(dcne_q_t *q, const uint8_t *f, size_t n) {
    if (n < DCNE_MIN || n > DCNE_MAX || !q->b || q->cap - dcne_q_used(q) < n + 2) return false;
    uint32_t h = q->head, m = q->cap - 1;
    q->b[h++ & m] = (uint8_t)n; q->b[h++ & m] = (uint8_t)(n >> 8);
    uint32_t a = q->cap - (h & m); if (a > n) a = (uint32_t)n;
    memcpy(q->b + (h & m), f, a); memcpy(q->b, f + a, n - a);
    __atomic_store_n(&q->head, h + (uint32_t)n, __ATOMIC_RELEASE);
    return true;
}
/* the next bytes in one piece; dcne_q_took() says how many of them went out */
static inline size_t dcne_q_peek(const dcne_q_t *q, const uint8_t **p) {
    uint32_t u = dcne_q_used(q), t = q->tail & (q->cap - 1), a = q->cap - t;
    *p = q->b + t;
    return u < a ? u : a;
}
static inline void dcne_q_took(dcne_q_t *q, size_t n) { __atomic_store_n(&q->tail, q->tail + (uint32_t)n, __ATOMIC_RELEASE); }

/* ---- what a frame says ---- */
static inline uint32_t dcne__32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

typedef struct { uint8_t type; bool from_server, server_id; uint32_t ciaddr, yiaddr; } dcne_dhcp_t;   /* type 0: none (BOOTP) */
static inline bool dcne_dhcp(const uint8_t *f, size_t n, dcne_dhcp_t *d) {
    if (n < 14 + 20 + 8 + 240 || f[12] != 0x08 || f[13] != 0x00 || (f[14] >> 4) != 4 || f[23] != 17 || (f[20] & 0x1F) || f[21]) return false;
    size_t hl = (size_t)(f[14] & 15) * 4;
    if (hl < 20 || n < 14 + hl + 8 + 240) return false;
    const uint8_t *u = f + 14 + hl, *b = u + 8;
    unsigned sp = (unsigned)u[0] << 8 | u[1], dp = (unsigned)u[2] << 8 | u[3];
    if (dp == 67 && b[0] == 1) d->from_server = false;
    else if (sp == 67 && dp == 68 && b[0] == 2) d->from_server = true;
    else return false;
    if (dcne__32(b + 236) != 0x63825363u) return false;
    d->type = 0; d->server_id = false; d->ciaddr = dcne__32(b + 12); d->yiaddr = dcne__32(b + 16);
    const uint8_t *o = b + 240; size_t ol = n - (size_t)(o - f);
    for (size_t i = 0; i + 1 < ol && o[i] != 255; ) {
        if (!o[i]) { i++; continue; }
        size_t l = o[i + 1];
        if (i + 2 + l > ol) break;
        if (o[i] == 53 && l) d->type = o[i + 2];
        if (o[i] == 54 && l == 4) d->server_id = true;
        i += 2 + l;
    }
    return true;
}
/* the sender's address: IPv4, or ARP's; 0 = none, or not one a host has */
static inline uint32_t dcne__src(const uint8_t *f, size_t n) {
    uint32_t a = 0;
    if (n >= 34 && f[12] == 0x08 && f[13] == 0x00 && (f[14] >> 4) == 4) a = dcne__32(f + 26);
    else if (n >= 42 && f[12] == 0x08 && f[13] == 0x06) a = dcne__32(f + 28);
    return (a >> 24) == 0 || (a >> 24) == 127 || (a >> 28) >= 0xE ? 0 : a;
}

/* ---- where a frame goes ---- */
enum { DCNE_R_NONE = 0, DCNE_R_BOX, DCNE_R_DCNET };
enum { DCNE_TO_BOX = 0, DCNE_TO_DCNET };
enum { DCNE_EV_NEW = 1,        /* a program starts (or moves to the other network) */
       DCNE_EV_STOP = 2,       /* the connection to DCNet is of no use any more: close it */
       DCNE_EV_BYE = 4,        /* the program gave its address back: send this, then close */
       DCNE_EV_FIXED = 8 };    /* DCNet is chosen, but this program has a fixed address */
typedef struct {
    uint8_t route, iface;      /* iface: 1 the cable's W5500, 2 the wired port */
    uint32_t lease, offer;     /* the address DCNet gave / offered (host order) */
    uint32_t was;              /* the one before: a last packet from it (a program that ends) decides nothing */
} dcne_t;

static inline void dcne__forget(dcne_t *s) { if (s->lease) s->was = s->lease; s->lease = s->offer = 0; }

/* a frame from the Dreamcast; box_ip/box_mask: the addresses this box's own DHCP gives */
static inline int dcne_from_dc(dcne_t *s, uint8_t iface, const uint8_t *f, size_t n, const uint8_t box_mac[6],
                               uint32_t box_ip, uint32_t box_mask, bool dcnet_chosen, unsigned *ev) {
    *ev = 0;
    if (s->iface != iface) {                           /* the Dreamcast is on the other way in now */
        if (s->route == DCNE_R_DCNET) *ev |= DCNE_EV_STOP;
        s->iface = iface; s->route = DCNE_R_NONE; dcne__forget(s);
    }
    dcne_dhcp_t d;
    if (dcne_dhcp(f, n, &d) && !d.from_server) {
        /* DISCOVER, or a REQUEST for an address from an earlier start (no server named, none in use) */
        if (d.type == 1 || (d.type == 3 && !d.ciaddr && !d.server_id)) {
            if (s->route == DCNE_R_DCNET && !dcnet_chosen) *ev |= DCNE_EV_STOP;
            s->route = dcnet_chosen ? DCNE_R_DCNET : DCNE_R_BOX;
            dcne__forget(s);
            *ev |= DCNE_EV_NEW;
        }
        if (s->route != DCNE_R_DCNET) return DCNE_TO_BOX;
        if (d.type == 7) { *ev |= DCNE_EV_BYE; s->route = DCNE_R_NONE; dcne__forget(s); }
        return DCNE_TO_DCNET;
    }
    if (n < DCNE_MIN) return DCNE_TO_BOX;
    uint32_t a = dcne__src(f, n);
    if (s->route == DCNE_R_DCNET) {
        if (!a || a == s->lease || a == s->offer || a == s->was) {
            bool box = !memcmp(f, box_mac, 6) || (n >= 34 && f[12] == 0x08 && f[13] == 0x00 && dcne__32(f + 30) == box_ip);
            return box ? DCNE_TO_BOX : DCNE_TO_DCNET;
        }
        *ev |= DCNE_EV_STOP | DCNE_EV_NEW | DCNE_EV_FIXED;   /* another program that never asked for an address */
        s->route = DCNE_R_BOX; dcne__forget(s);
        return DCNE_TO_BOX;
    }
    if (s->route == DCNE_R_NONE && a && a != s->was) {
        s->route = DCNE_R_BOX;
        if (dcnet_chosen && (a & box_mask) != (box_ip & box_mask)) *ev |= DCNE_EV_FIXED;   /* an address of this box's own DHCP: a program from before */
    }
    return DCNE_TO_BOX;
}

/* a frame from DCNet: true when the Dreamcast was given an address with it (s->lease) */
static inline bool dcne_to_dc(dcne_t *s, const uint8_t *f, size_t n) {
    dcne_dhcp_t d;
    if (s->route != DCNE_R_DCNET || !dcne_dhcp(f, n, &d) || !d.from_server) return false;
    if (d.type == 2) { s->offer = d.yiaddr; return false; }
    if (d.type == 6) { dcne__forget(s); return false; }
    if ((d.type != 5 && d.type != 0) || !d.yiaddr || d.yiaddr == s->lease) return false;
    s->lease = d.yiaddr;
    return true;
}
#endif
