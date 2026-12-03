/*
 * A Dreamcast with a fixed address of any network on the BBA socket or the cable's W5500, as
 * DreamPi BBA Link takes it (rules and tests: ../../firmware/dcfix_model.h):
 *   - proxy ARP: its ARP requests are answered with this box's MAC (its gateway, its DNS, its
 *     "own" network are all reached through the box);
 *   - lwIP learns its MAC (a made-up ARP reply to the box's address) and sends to it directly
 *     although it is outside 192.168.98.0/24 (the next-hop hook below);
 *   - routing to its address: dcside_route (dc_eth.c), or dclan.c when it is a home address.
 * Both interfaces' frames pass here in lwIP's thread (the input function is wrapped, as dclan.c
 * does for the uplink), so the answers leave through lwIP's own output path.
 */
#include <string.h>
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/tcpip.h"
#include "lwip/etharp.h"
#include "netif/ethernet.h"
#include "dcfix_model.h"
#include "app.h"

static struct netif *dcn[2];                     /* the Dreamcast-side interfaces (wrapped) */
static uint32_t answered, learnt;

static bool is_dc_side(const struct netif *n) { return n && (n == dcn[0] || n == dcn[1]); }

static void feed_learn(struct netif *inp, const uint8_t dc_mac[6], uint32_t dc) {
    struct pbuf *q = pbuf_alloc(PBUF_RAW, DCF_ARP_LEN, PBUF_RAM);
    if (!q) return;
    dcf_learn((uint8_t *)q->payload, dc_mac, dc, inp->hwaddr, lwip_ntohl(ip4_addr_get_u32(netif_ip4_addr(inp))));
    ethernet_input(q, inp);                      /* lwIP keeps the entry (a reply to its own address) and frees q */
    learnt++;
}

/* lwIP's thread */
static err_t dc_in(struct pbuf *p, struct netif *inp) {
    if (p->len < 14) return ethernet_input(p, inp);
    const uint8_t *f = (const uint8_t *)p->payload;
    uint32_t box = lwip_ntohl(ip4_addr_get_u32(netif_ip4_addr(inp))), mask = lwip_ntohl(ip4_addr_get_u32(netif_ip4_netmask(inp)));
    if (f[12] == 0x08 && f[13] == 0x06) {
        uint8_t r[DCF_ARP_LEN], l[DCF_ARP_LEN];
        if (dcf_arp(f, p->len, box, mask, inp->hwaddr, r, l) == DCF_ANSWERED) {
            struct pbuf *q = pbuf_alloc(PBUF_RAW, DCF_ARP_LEN, PBUF_RAM);
            if (q) { memcpy(q->payload, r, DCF_ARP_LEN); inp->linkoutput(inp, q); pbuf_free(q); answered++; }
            struct pbuf *k = pbuf_alloc(PBUF_RAW, DCF_ARP_LEN, PBUF_RAM);
            if (k) { memcpy(k->payload, l, DCF_ARP_LEN); ethernet_input(k, inp); learnt++; }
            pbuf_free(p);
            return ERR_OK;
        }
    } else if (f[12] == 0x08 && f[13] == 0x00) {
        uint32_t s = dcf_src_ip(f, p->len, box, mask);
        if (s && dcf_foreign(s, box, mask)) {    /* lwIP forgot it (ARP entries age out): learn it again */
            ip4_addr_t ia = { .addr = lwip_htonl(s) };
            struct eth_addr *ea; const ip4_addr_t *ip_ret;
            if (etharp_find_addr(inp, &ia, &ea, &ip_ret) < 0) feed_learn(inp, f + 6, s);
        }
    }
    return ethernet_input(p, inp);
}
static err_t wrapped_input(struct pbuf *p, struct netif *inp) { return tcpip_inpkt(p, inp, dc_in); }

/* core locked; again whenever the interface was added anew (its input is lwIP's again) */
static void wrap(int i, struct netif *n) {
    if (!n) return;
    dcn[i] = n;
    if (n->input == tcpip_input && (n->flags & NETIF_FLAG_ETHARP)) n->input = wrapped_input;
}
void dcfix_tick(void) {
    LOCK_TCPIP_CORE();
    wrap(0, dc_eth_netif());
    wrap(1, wired_dc_netif());
    UNLOCK_TCPIP_CORE();
}

/* lwIP's next-hop hook (hooks/dcl_lwip_hooks.h): on the Dreamcast side, an address outside the
   box's network is the Dreamcast itself, sent to directly (nothing else is on that cable) */
const ip4_addr_t *dcfix_gw(struct netif *n, const ip4_addr_t *dest) { return is_dc_side(n) ? dest : NULL; }

void dcfix_counts(uint32_t *ans, uint32_t *learn) { if (ans) *ans = answered; if (learn) *learn = learnt; }
