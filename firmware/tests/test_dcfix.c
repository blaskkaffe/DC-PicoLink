/* dcfix_model.h: a Dreamcast with a fixed address of any network on the Dreamcast-side Ethernet */
#include <stdio.h>
#include <assert.h>
#include "dcfix_model.h"

static int checks;
#define CHECK(x) do { assert(x); checks++; } while (0)

static const uint8_t dc_mac[6] = { 0x00, 0xD0, 0xF1, 0x01, 0x02, 0x03 }, box_mac[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const uint32_t box = 0xC0A86201u, mask = 0xFFFFFF00u;

static void arp_req(uint8_t f[42], const uint8_t *smac, uint32_t s, uint32_t t) {
    memset(f, 0xFF, 6); memcpy(f + 6, smac, 6); f[12] = 8; f[13] = 6;
    uint8_t *a = f + 14;
    a[0] = 0; a[1] = 1; a[2] = 8; a[3] = 0; a[4] = 6; a[5] = 4; a[6] = 0; a[7] = 1;
    memcpy(a + 8, smac, 6); dcf__put32(a + 14, s); memset(a + 18, 0, 6); dcf__put32(a + 24, t);
}
static void ip_frame(uint8_t f[60], uint32_t src, uint32_t dst) {
    memset(f, 0, 60); memcpy(f, box_mac, 6); memcpy(f + 6, dc_mac, 6); f[12] = 8; f[13] = 0;
    f[14] = 0x45; f[16] = 0; f[17] = 46; f[22] = 64; f[23] = 17;
    dcf__put32(f + 26, src); dcf__put32(f + 30, dst);
}

int main(void) {
    uint8_t f[60], r[42], l[42];
    const uint32_t home_dc = 0xC0A80063u /* 192.168.0.99 */, home_gw = 0xC0A80001u, old = 0x0A000005u;

    /* the address from its frames: any network */
    ip_frame(f, home_dc, 0x08080808u); CHECK(dcf_src_ip(f, 60, box, mask) == home_dc);
    ip_frame(f, 0xC0A86214u, 0x08080808u); CHECK(dcf_src_ip(f, 60, box, mask) == 0xC0A86214u);   /* 192.168.98.20 too */
    ip_frame(f, 0, 0xFFFFFFFFu); CHECK(dcf_src_ip(f, 60, box, mask) == 0);                        /* DHCP DISCOVER */
    ip_frame(f, box, 0x08080808u); CHECK(dcf_src_ip(f, 60, box, mask) == 0);
    ip_frame(f, 0xC0A862FFu, 1); CHECK(dcf_src_ip(f, 60, box, mask) == 0);                        /* .255 of the box's network */
    ip_frame(f, 0xA9FE0102u, 1); CHECK(dcf_src_ip(f, 60, box, mask) == 0);                        /* link-local */
    ip_frame(f, 0x7F000001u, 1); CHECK(dcf_src_ip(f, 60, box, mask) == 0);
    ip_frame(f, 0xE0000001u, 1); CHECK(dcf_src_ip(f, 60, box, mask) == 0);
    ip_frame(f, home_dc, 1); CHECK(dcf_src_ip(f, 33, box, mask) == 0);                            /* short */
    arp_req(f, dc_mac, home_dc, home_gw); CHECK(dcf_src_ip(f, 42, box, mask) == home_dc);          /* from its ARP as well */
    CHECK(dcf_host_ok(0xC0A800FFu, box, mask));                                                   /* .255 of another /24 may be a /16 host */

    /* a home-network Dreamcast asks for its gateway: the box answers with its MAC */
    arp_req(f, dc_mac, home_dc, home_gw);
    CHECK(dcf_arp(f, 42, box, mask, box_mac, r, l) == DCF_ANSWERED);
    CHECK(!memcmp(r, dc_mac, 6) && !memcmp(r + 6, box_mac, 6) && r[12] == 8 && r[13] == 6);
    CHECK(r[21] == 2 && !memcmp(r + 22, box_mac, 6) && dcf__get32(r + 28) == home_gw);
    CHECK(!memcmp(r + 32, dc_mac, 6) && dcf__get32(r + 38) == home_dc);
    /* ... and lwIP learns the Dreamcast: a reply to the box's own address */
    CHECK(!memcmp(l, box_mac, 6) && !memcmp(l + 6, dc_mac, 6) && l[21] == 2);
    CHECK(!memcmp(l + 22, dc_mac, 6) && dcf__get32(l + 28) == home_dc && !memcmp(l + 32, box_mac, 6) && dcf__get32(l + 38) == box);
    /* its DNS, another home device, an old network's gateway: all answered */
    arp_req(f, dc_mac, home_dc, 0xC0A80032u); CHECK(dcf_arp(f, 42, box, mask, box_mac, r, l) == DCF_ANSWERED && dcf__get32(r + 28) == 0xC0A80032u);
    arp_req(f, dc_mac, old, 0x0A000001u); CHECK(dcf_arp(f, 60, box, mask, box_mac, r, l) == DCF_ANSWERED && dcf__get32(r + 38) == old);
    arp_req(f, dc_mac, home_dc, box); CHECK(dcf_arp(f, 42, box, mask, box_mac, r, l) == DCF_ANSWERED);   /* even for the box */

    /* lwIP's own: a 192.168.98.x Dreamcast, probes, announcements, replies, other ARP */
    arp_req(f, dc_mac, 0xC0A86214u, box); CHECK(dcf_arp(f, 42, box, mask, box_mac, r, l) == DCF_PASS);
    arp_req(f, dc_mac, 0, home_dc); CHECK(dcf_arp(f, 42, box, mask, box_mac, r, l) == DCF_PASS);        /* address probe */
    arp_req(f, dc_mac, home_dc, home_dc); CHECK(dcf_arp(f, 42, box, mask, box_mac, r, l) == DCF_PASS);  /* gratuitous */
    arp_req(f, dc_mac, home_dc, 0); CHECK(dcf_arp(f, 42, box, mask, box_mac, r, l) == DCF_PASS);
    arp_req(f, dc_mac, home_dc, home_gw); f[21] = 2; CHECK(dcf_arp(f, 42, box, mask, box_mac, r, l) == DCF_PASS);   /* a reply */
    arp_req(f, dc_mac, home_dc, home_gw); f[17] = 0x01; CHECK(dcf_arp(f, 42, box, mask, box_mac, r, l) == DCF_PASS); /* not IPv4 */
    arp_req(f, dc_mac, home_dc, home_gw); CHECK(dcf_arp(f, 41, box, mask, box_mac, r, l) == DCF_PASS);              /* short */
    uint8_t mc[6] = { 0x01, 0, 0x5E, 0, 0, 1 };
    arp_req(f, mc, home_dc, home_gw); CHECK(dcf_arp(f, 42, box, mask, box_mac, r, l) == DCF_PASS);
    ip_frame(f, home_dc, home_gw); CHECK(dcf_arp(f, 60, box, mask, box_mac, r, l) == DCF_PASS);        /* not ARP */

    printf("%d checks ok\n", checks);
    return 0;
}
