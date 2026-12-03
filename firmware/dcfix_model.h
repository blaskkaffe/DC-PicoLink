/*
 * A Dreamcast with a fixed address of any network on the box's Dreamcast-side Ethernet (the BBA
 * socket, the cable's W5500), as DreamPi BBA Link takes it ("keep your existing BBA settings").
 * The box is 192.168.98.1/24 there; a Dreamcast set to, say, 192.168.0.99 with gateway
 * 192.168.0.1 asks ARP for 192.168.0.1 and would never get an answer.
 *
 *   - proxy ARP (BBA Link: proxy_arp on the Dreamcast's link): an ARP request from a Dreamcast
 *     whose address is outside the box's network is answered with the box's MAC, whatever it asks
 *     for, so its gateway, its DNS and anything on its "own" network are reached through the box.
 *   - the box learns where the Dreamcast is: a made-up ARP reply "the Dreamcast's address is at
 *     its MAC", addressed to the box, goes into lwIP's ARP code (which keeps such an entry only
 *     for replies to the box's own address); the routing and next-hop hooks do the rest.
 * Addresses a Dreamcast inside 192.168.98.0/24 has, and its ARP, stay with lwIP as before.
 * Frames: Ethernet II, no FCS. Addresses in host order.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define DCF_ARP_LEN 42                      /* Ethernet header + ARP for IPv4 */

static inline uint32_t dcf__get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline void dcf__put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* an address a Dreamcast can have: unicast, not 0/8, loopback, link-local, multicast, the box;
   inside the box's network not its network or broadcast address */
static inline bool dcf_host_ok(uint32_t a, uint32_t box, uint32_t mask) {
    if (a == box || (a >> 24) == 0 || (a >> 24) == 127 || (a >> 28) >= 0xE) return false;
    if ((a & 0xFFFF0000u) == 0xA9FE0000u) return false;                       /* 169.254/16 */
    if ((a & mask) == (box & mask) && ((a & ~mask) == 0 || (a | mask) == 0xFFFFFFFFu)) return false;
    return true;
}
static inline bool dcf_foreign(uint32_t a, uint32_t box, uint32_t mask) { return (a & mask) != (box & mask); }

/* the Dreamcast's address from one of its frames (IPv4 source, or an ARP sender), 0 if none;
   any network (ethsrc_model.h's ethsrc_dc_ip() takes 192.168.98.x only) */
static inline uint32_t dcf_src_ip(const uint8_t *f, size_t n, uint32_t box, uint32_t mask) {
    uint32_t a;
    if (n >= 34 && f[12] == 0x08 && f[13] == 0x00 && (f[14] >> 4) == 4) a = dcf__get32(f + 26);
    else if (n >= DCF_ARP_LEN && f[12] == 0x08 && f[13] == 0x06 && f[14] == 0 && f[15] == 1 && f[16] == 8 && f[17] == 0) a = dcf__get32(f + 28);
    else return 0;
    return dcf_host_ok(a, box, mask) ? a : 0;
}

/* an ARP reply frame: `who` is at `who_mac`, sent from src_mac to (to, to_mac) */
static inline void dcf_arp_reply(uint8_t o[DCF_ARP_LEN], const uint8_t src_mac[6], const uint8_t who_mac[6], uint32_t who,
                                 const uint8_t to_mac[6], uint32_t to) {
    memcpy(o, to_mac, 6); memcpy(o + 6, src_mac, 6); o[12] = 0x08; o[13] = 0x06;
    uint8_t *a = o + 14;
    a[0] = 0; a[1] = 1; a[2] = 8; a[3] = 0; a[4] = 6; a[5] = 4; a[6] = 0; a[7] = 2;
    memcpy(a + 8, who_mac, 6); dcf__put32(a + 14, who);
    memcpy(a + 18, to_mac, 6); dcf__put32(a + 24, to);
}

/* the made-up reply that teaches lwIP the Dreamcast's MAC: from it, to the box */
static inline void dcf_learn(uint8_t o[DCF_ARP_LEN], const uint8_t dc_mac[6], uint32_t dc, const uint8_t box_mac[6], uint32_t box) {
    dcf_arp_reply(o, dc_mac, dc_mac, dc, box_mac, box);
}

enum { DCF_PASS = 0, DCF_ANSWERED = 1 };
/* an ARP frame from the Dreamcast side. DCF_ANSWERED: `reply` is the answer for the Dreamcast,
   `learn` the frame for lwIP; the request itself is not needed any more. DCF_PASS: lwIP's. */
static inline int dcf_arp(const uint8_t *f, size_t n, uint32_t box, uint32_t mask, const uint8_t box_mac[6],
                          uint8_t reply[DCF_ARP_LEN], uint8_t learn[DCF_ARP_LEN]) {
    if (n < DCF_ARP_LEN || f[12] != 0x08 || f[13] != 0x06) return DCF_PASS;
    const uint8_t *a = f + 14;
    if (a[0] != 0 || a[1] != 1 || a[2] != 8 || a[3] != 0 || a[4] != 6 || a[5] != 4 || a[6] != 0 || a[7] != 1) return DCF_PASS;   /* an Ethernet/IPv4 request */
    uint32_t s = dcf__get32(a + 14), t = dcf__get32(a + 24);
    if (!dcf_host_ok(s, box, mask) || !dcf_foreign(s, box, mask)) return DCF_PASS;   /* a 192.168.98.x Dreamcast, or a probe from 0.0.0.0 */
    if (t == s || !t) return DCF_PASS;                                                   /* announcing or checking its own address */
    if (a[8] & 1) return DCF_PASS;                                                       /* a multicast sender MAC: nonsense */
    dcf_arp_reply(reply, box_mac, box_mac, t, a + 8, s);
    dcf_learn(learn, a + 8, s, box_mac, box);
    return DCF_ANSWERED;
}
