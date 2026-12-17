/*
 * The Dreamcast's own address on the home network, as on a DreamPi (dreampi.py).
 *
 * DreamPi: autoconfigure_ppp() takes the gateway's /24 and counts down from .100 for the first
 * free address (find_next_unused_ip): that is the Pi's end of the PPP link (usually .99), the
 * next free one below is the Dreamcast's (usually .98). pppd "proxyarp" answers ARP for the
 * Dreamcast's address, so the router sees it as a device of its own; no NAT on the Pi. With the
 * VPN up the Dreamcast gets tun+1 over PPP and iptables maps it 1:1 to that address (SNAT for
 * what does not go into the tunnel, DNAT for what comes in for it). UPnP points at it.
 *
 * Here: the same pick, the same 1:1 rewrite (stateless, so it is what SNAT/DNAT of one address
 * does), and the ARP answer. Host-compilable; esp32/main/dclan.c is the glue to lwIP.
 * Addresses are host order.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* ---- the pick (find_next_unused_ip, twice) ---- */
typedef bool (*dcl_used_fn)(void *ctx, uint32_t ip);

/* gw: the uplink's gateway, own: the box's uplink address, mask: the uplink's netmask (0 = /24).
   A /24 or bigger network: DreamPi's way (the gateway's /24, down from .99). A smaller one (a
   phone hotspot's /28, say): the highest free addresses that exist in it. false = nothing free. */
static inline bool dcl_pick(uint32_t gw, uint32_t own, uint32_t mask, dcl_used_fn used, void *ctx, uint32_t *this_ip, uint32_t *dc_ip) {
    if (!mask) mask = 0xffffff00u;
    uint32_t net, top;
    if (mask <= 0xffffff00u) { net = gw & 0xffffff00u; top = 99; }          /* as dreampi.py: split('.')[:3] + .100 down */
    else { net = gw & mask; top = (~mask) - 1; if (top > 99) top = 99; }      /* small subnet: below its broadcast address */
    uint32_t found[2]; int k = 0;
    for (uint32_t h = top; h >= 1 && k < 2; h--) {
        uint32_t a = net | h;
        if (a == gw || a == own) continue;
        if (used && used(ctx, a)) continue;
        found[k++] = a;
    }
    if (k < 2) return false;
    *this_ip = found[0];
    *dc_ip = found[1];
    return true;
}

/* ---- checksums (RFC 1624: HC' = ~(~HC + ~m + m')) ---- */
static inline uint16_t dcl_csum_fix(uint16_t c, uint32_t old, uint32_t neu) {
    uint32_t s = (uint16_t)~c;
    s += (uint16_t)~(old >> 16); s += (uint16_t)~(old & 0xffff);
    s += neu >> 16; s += neu & 0xffff;
    while (s >> 16) s = (s & 0xffff) + (s >> 16);
    return (uint16_t)~s;
}

/* a packet seen through accessors (a flat buffer in the tests, an lwIP pbuf chain on the box) */
typedef struct {
    uint8_t (*get)(void *ctx, size_t off);
    void (*put)(void *ctx, size_t off, uint8_t v);
    void *ctx;
    size_t len;
} dcl_pkt_t;

static inline uint32_t dcl_rd16(const dcl_pkt_t *p, size_t o) { return (uint32_t)p->get(p->ctx, o) << 8 | p->get(p->ctx, o + 1); }
static inline uint32_t dcl_rd32(const dcl_pkt_t *p, size_t o) { return dcl_rd16(p, o) << 16 | dcl_rd16(p, o + 2); }
static inline void dcl_wr16(const dcl_pkt_t *p, size_t o, uint32_t v) { p->put(p->ctx, o, (uint8_t)(v >> 8)); p->put(p->ctx, o + 1, (uint8_t)v); }

enum { DCL_SRC = 12, DCL_DST = 16 };

/* Replace the source (DCL_SRC) or destination (DCL_DST) address, fixing the IP checksum and the
   TCP/UDP checksum (pseudo header). Returns false (untouched) for anything that is not IPv4. */
static inline bool dcl_rewrite(const dcl_pkt_t *p, int which, uint32_t neu) {
    if (p->len < 20 || (p->get(p->ctx, 0) >> 4) != 4) return false;
    size_t hl = (size_t)(p->get(p->ctx, 0) & 15) * 4;
    if (hl < 20 || p->len < hl) return false;
    uint32_t old = dcl_rd32(p, (size_t)which);
    if (old == neu) return true;
    dcl_wr16(p, (size_t)which, neu >> 16);
    dcl_wr16(p, (size_t)which + 2, neu & 0xffff);
    dcl_wr16(p, 10, dcl_csum_fix((uint16_t)dcl_rd16(p, 10), old, neu));
    bool first_frag = ((dcl_rd16(p, 6) & 0x1fff) == 0);
    if (!first_frag) return true;
    uint8_t proto = p->get(p->ctx, 9);
    if (proto == 6 && p->len >= hl + 18) {
        dcl_wr16(p, hl + 16, dcl_csum_fix((uint16_t)dcl_rd16(p, hl + 16), old, neu));
    } else if (proto == 17 && p->len >= hl + 8) {
        uint16_t c = (uint16_t)dcl_rd16(p, hl + 6);
        if (c) {                                   /* 0 = no checksum: stays 0 */
            c = dcl_csum_fix(c, old, neu);
            dcl_wr16(p, hl + 6, c ? c : 0xffff);
        }
    }
    return true;
}

/* ---- which address to change on a packet (the 1:1 map, DreamPi's SNAT/DNAT on eth0 and tun0) ----
 * in   the Dreamcast's address where it is connected now (PPP's tun+1 or home address, or its
 *      192.168.98.x on the cable's W5500 / the BBA port)
 * lan  its home address; vpn its tunnel address (tun+1, 0 = no tunnel)
 * Into the tunnel it must be tun+1 (the VPN server routes only that address to this box), out of
 * the tunnel tun+1 goes back to `in`; everything else leaves as the home address and comes back
 * to `in`. Over PPP with the VPN up at dial time in == tun+1 and nothing changes in the tunnel;
 * the W5500 and BBA paths, and a call dialled before the tunnel came up, need both rewrites.
 * Returns DCL_SRC / DCL_DST and the new address in *neu, or 0 for "leave it". */
typedef enum { DCL_FROM_DC, DCL_FROM_UPLINK, DCL_FROM_TUNNEL, DCL_FROM_OTHER } dcl_from_t;
typedef enum { DCL_TO_TUNNEL, DCL_TO_OUTSIDE, DCL_TO_LOCAL } dcl_to_t;   /* routed into the tunnel, out another interface, to this box/broadcast */
static inline int dcl_map(dcl_from_t from, dcl_to_t to, uint32_t dst, uint32_t in, uint32_t lan, uint32_t vpn, uint32_t *neu) {
    if (!in) return 0;
    if (from == DCL_FROM_DC) {
        if (to == DCL_TO_TUNNEL) { if (vpn && in != vpn) { *neu = vpn; return DCL_SRC; } return 0; }
        if (to == DCL_TO_OUTSIDE && lan && in != lan) { *neu = lan; return DCL_SRC; }
        return 0;
    }
    if (from == DCL_FROM_TUNNEL && vpn && dst == vpn && in != vpn) { *neu = in; return DCL_DST; }
    if (from == DCL_FROM_UPLINK && lan && dst == lan && in != lan) { *neu = in; return DCL_DST; }
    return 0;
}

/* ---- ARP (the 28-byte ARP payload after the Ethernet header) ---- */
/* an ARP request asking for `target`? fills the asker's MAC and address */
static inline bool dcl_arp_asks_for(const uint8_t *a, size_t n, uint32_t target, uint8_t asker_mac[6], uint32_t *asker_ip) {
    if (n < 28) return false;
    if (a[0] != 0 || a[1] != 1 || a[2] != 8 || a[3] != 0 || a[4] != 6 || a[5] != 4) return false;   /* Ethernet/IPv4 */
    if (a[6] != 0 || a[7] != 1) return false;                                                           /* request */
    uint32_t tip = (uint32_t)a[24] << 24 | (uint32_t)a[25] << 16 | (uint32_t)a[26] << 8 | a[27];
    if (tip != target) return false;
    uint32_t sip = (uint32_t)a[14] << 24 | (uint32_t)a[15] << 16 | (uint32_t)a[16] << 8 | a[17];
    if (sip == target) return false;              /* someone probing for itself: not a question for us */
    memcpy(asker_mac, a + 8, 6);
    *asker_ip = sip;
    return true;
}

/* another device says it has `ip` (any ARP packet with that sender address and another MAC) */
static inline bool dcl_arp_claims(const uint8_t *a, size_t n, uint32_t ip, const uint8_t our_mac[6]) {
    if (n < 28 || a[2] != 8 || a[3] != 0) return false;
    uint32_t sip = (uint32_t)a[14] << 24 | (uint32_t)a[15] << 16 | (uint32_t)a[16] << 8 | a[17];
    return sip == ip && memcmp(a + 8, our_mac, 6) != 0;
}

/* the answer: `ip` is at our_mac */
static inline void dcl_arp_reply(uint8_t out[28], const uint8_t our_mac[6], uint32_t ip, const uint8_t to_mac[6], uint32_t to_ip) {
    static const uint8_t hdr[6] = { 0, 1, 8, 0, 6, 4 };
    memcpy(out, hdr, 6);
    out[6] = 0; out[7] = 2;
    memcpy(out + 8, our_mac, 6);
    out[14] = (uint8_t)(ip >> 24); out[15] = (uint8_t)(ip >> 16); out[16] = (uint8_t)(ip >> 8); out[17] = (uint8_t)ip;
    memcpy(out + 18, to_mac, 6);
    out[24] = (uint8_t)(to_ip >> 24); out[25] = (uint8_t)(to_ip >> 16); out[26] = (uint8_t)(to_ip >> 8); out[27] = (uint8_t)to_ip;
}

/* ---- the box's own requests sent as the home address (UPnP to the router, dclan.c dclan_as_home):
   their answers are this box's, also the late ones (the router's last ACK after the box closed the
   connection, a retransmission) that come after the request ended. Those went to the Dreamcast:
   one stray TCP ACK per UPnP mapping, 216 at every start (field log 2026-12-09). The ports of the
   last requests stay this box's for DCL_RECENT_MS. ---- */
#define DCL_RECENT_N  16
#define DCL_RECENT_MS 15000u
typedef struct { uint16_t port[DCL_RECENT_N]; uint8_t proto[DCL_RECENT_N]; uint32_t peer[DCL_RECENT_N], at[DCL_RECENT_N]; int next; } dcl_recent_t;
/* times are kept as when added and compared as time since (unsigned): a signed `until - now` read old
   entries as recent again after 24.8 days, a box on constant USB power gets there (2026-12-17) */

static inline void dcl_recent_add(dcl_recent_t *r, uint16_t port, uint8_t proto, uint32_t peer, uint32_t now_ms) {
    if (!port) return;
    int i = r->next++ % DCL_RECENT_N;
    r->port[i] = port; r->proto[i] = proto; r->peer[i] = peer; r->at[i] = now_ms;
}
/* is this packet (from peer to the home address, to port dport) the answer to one of the box's recent requests? */
static inline bool dcl_recent_has(const dcl_recent_t *r, uint16_t dport, uint8_t proto, uint32_t peer, uint32_t now_ms) {
    for (int i = 0; i < DCL_RECENT_N; i++)
        if (r->port[i] && r->port[i] == dport && r->proto[i] == proto && r->peer[i] == peer && now_ms - r->at[i] < DCL_RECENT_MS) return true;
    return false;
}
