/* IPv4 rules on Ethernet frames (ipfilter_model.h): TTL 64, PowerSmash double SYN, what must pass untouched */
#include <stdio.h>
#include <stdlib.h>
#include "../ipfilter_model.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static size_t frame(uint8_t *f, bool vlan, uint16_t type, uint8_t ttl, uint8_t proto, uint32_t dst, uint16_t sport, uint8_t flags) {
    size_t o = 0;
    memset(f, 0, 200);
    memset(f, 0xAA, 6); memset(f + 6, 0xBB, 6); o = 12;
    if (vlan) { f[o++] = 0x81; f[o++] = 0x00; f[o++] = 0x00; f[o++] = 0x05; }
    f[o++] = (uint8_t)(type >> 8); f[o++] = (uint8_t)type;
    uint8_t *ip = f + o;
    ip[0] = 0x45; ip[2] = 0; ip[3] = 40; ip[8] = ttl; ip[9] = proto;
    ip[12] = 192; ip[13] = 168; ip[14] = 99; ip[15] = 20;
    ip[16] = (uint8_t)(dst >> 24); ip[17] = (uint8_t)(dst >> 16); ip[18] = (uint8_t)(dst >> 8); ip[19] = (uint8_t)dst;
    uint16_t c = ipf__sum(ip, 20); ip[10] = (uint8_t)(c >> 8); ip[11] = (uint8_t)c;
    ip[20] = (uint8_t)(sport >> 8); ip[21] = (uint8_t)sport; ip[33] = flags;
    return o + 40;
}


/* an IPv4 packet: 20-byte header, src a, dst b, protocol, l4 bytes; checksums valid */
static size_t pkt(uint8_t *ip, uint32_t a, uint32_t b, uint8_t proto, const uint8_t *l4, size_t l4n) {
    memset(ip, 0, 20 + l4n);
    ip[0] = 0x45; ip[2] = (uint8_t)((20 + l4n) >> 8); ip[3] = (uint8_t)(20 + l4n); ip[8] = 64; ip[9] = proto;
    ipf__put32(ip + 12, a); ipf__put32(ip + 16, b);
    memcpy(ip + 20, l4, l4n);
    ipf__fix_sums(ip, 20, ip + 20, l4n, proto == 6 ? 16 : 6);
    return 20 + l4n;
}
/* independent check: header sum and pseudo-header sum both fold to 0xFFFF */
static int sums_ok(const uint8_t *ip) {
    size_t tot = (size_t)(ip[2] << 8 | ip[3]);
    if (ipf__sum(ip, 20) != 0) return 0;
    uint32_t s = 0;
    for (int i = 12; i < 20; i += 2) s += (uint32_t)(ip[i] << 8 | ip[i + 1]);
    s += ip[9]; s += (uint32_t)(tot - 20);
    for (size_t i = 20; i + 1 < tot; i += 2) s += (uint32_t)(ip[i] << 8 | ip[i + 1]);
    if ((tot - 20) & 1) s += (uint32_t)ip[tot - 1] << 8;
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return s == 0xFFFF;
}

int main(void) {
    ipf_t h; memset(&h, 0, sizeof h);
    uint8_t f[200]; uint8_t g[200];

    size_t n = frame(f, false, 0x0800, 30, 17, 0x08080808, 5000, 0);
    memcpy(g, f, n);
    CHECK(ipf_ether(&h, f, n, 0));
    CHECK(f[14 + 8] == 65 && ipf__sum(f + 14, 20) == 0);                   /* checksum is still valid */
    CHECK(!memcmp(f, g, 14) && !memcmp(f + 14 + 12, g + 14 + 12, n - 14 - 12));   /* nothing else changed */
    CHECK(h.ttl_fixed == 1);
    CHECK(ipf_ether(&h, f, n, 0) && h.ttl_fixed == 1);                      /* already 65: no change */

    n = frame(f, true, 0x0800, 3, 1, 0x01010101, 0, 0);                     /* behind a VLAN tag */
    CHECK(ipf_ether(&h, f, n, 0) && f[18 + 8] == 65 && ipf__sum(f + 18, 20) == 0);

    n = frame(f, false, 0x0806, 3, 1, 0x01010101, 0, 0);                    /* ARP: untouched */
    memcpy(g, f, n); CHECK(ipf_ether(&h, f, n, 0) && !memcmp(f, g, n));
    n = frame(f, false, 0x86DD, 3, 1, 0x01010101, 0, 0);                    /* IPv6: untouched */
    memcpy(g, f, n); CHECK(ipf_ether(&h, f, n, 0) && !memcmp(f, g, n));
    CHECK(ipf_ether(&h, f, 13, 0) && ipf_ether(&h, f, 20, 0));              /* short: passes */
    n = frame(f, false, 0x0800, 3, 1, 0x01010101, 0, 0); f[14] = 0x65;     /* version 6 in an IPv4 frame */
    memcpy(g, f, n); CHECK(ipf_ether(&h, f, n, 0) && !memcmp(f, g, n));
    f[14] = 0x4F; CHECK(ipf_ether(&h, f, 40, 0));                           /* header longer than the frame: passes */

    /* PowerSmash */
    n = frame(f, false, 0x0800, 64, 6, 0x0A0B0C0D, 3203, 0x02);
    CHECK(ipf_ether(&h, f, n, 1000));
    n = frame(f, false, 0x0800, 64, 6, 0x0A0B0C0D, 3203, 0x02);
    CHECK(!ipf_ether(&h, f, n, 1100) && h.syn_dropped == 1);
    n = frame(f, false, 0x0800, 64, 6, 0x0A0B0C0D, 3203, 0x10);             /* an ACK is never looked at */
    CHECK(ipf_ether(&h, f, n, 1101));
    n = frame(f, false, 0x0800, 64, 6, 0x0A0B0C0D, 4000, 0x02);             /* other source port */
    CHECK(ipf_ether(&h, f, n, 1102));
    n = frame(f, true, 0x0800, 64, 6, 0x0A0B0C0D, 3203, 0x02);              /* and behind a VLAN tag */
    CHECK(!ipf_ether(&h, f, n, 1103) && h.syn_dropped == 2);
    n = frame(f, false, 0x0800, 64, 6, 0x0A0B0C0D, 3203, 0x02);
    CHECK(ipf_ether(&h, f, n, 2500));                                       /* more than a second after the last drop */


    /* dcgamespy: SYN+PSH from the DC loses PSH; SYN alone and SYN+ACK+PSH untouched */
    {
        uint8_t ip[100], tcp[20] = {0x04,0x00, 0x1A,0x0A, 0,0,0,1, 0,0,0,0, 0x50, 0x0A, 0x20,0x00};
        size_t m = pkt(ip, 0x0A400002, 0x08080808, 6, tcp, 20);
        CHECK(ipf_packet(&h, ip, m, 5000) && ip[33] == 0x02 && sums_ok(ip) && h.gamespy_fixed == 1);
        tcp[13] = 0x02; m = pkt(ip, 0x0A400002, 0x08080808, 6, tcp, 20);
        CHECK(ipf_packet(&h, ip, m, 5000) && ip[33] == 0x02 && h.gamespy_fixed == 1);
        tcp[13] = 0x1A; m = pkt(ip, 0x0A400002, 0x08080808, 6, tcp, 20);
        CHECK(ipf_packet(&h, ip, m, 5000) && ip[33] == 0x1A && h.gamespy_fixed == 1);
    }
    /* dcvoip: UDP 1285->1285, UDP length 64: address at IP offset 70 */
    {
        uint8_t ip[200], u[64]; memset(u, 0x11, sizeof u);
        u[0] = 0x05; u[1] = 0x05; u[2] = 0x05; u[3] = 0x05; u[4] = 0; u[5] = 64;
        size_t m = pkt(ip, 0x0A400002, 0x05060708, 17, u, 64);
        CHECK(ipf_packet(&h, ip, m, 6000) && ipf__get32(ip + 70) == 0x11111111);   /* public IP unknown: one-way */
        h.public_ip = 0x51525354;
        m = pkt(ip, 0x0A400002, 0x05060708, 17, u, 64);
        CHECK(ipf_packet(&h, ip, m, 6000) && ipf__get32(ip + 70) == 0x51525354 && sums_ok(ip));
        m = pkt(ip, 0x05060708, 0x0A400002, 17, u, 64);                       /* to the DC: the sender's address */
        ipf_to_dc(&h, ip, m);
        CHECK(ipf__get32(ip + 70) == 0x05060708 && sums_ok(ip));
        u[5] = 32; m = pkt(ip, 0x05060708, 0x0A400002, 17, u, 32);            /* UDP length 32: offset 42 */
        ipf_to_dc(&h, ip, m);
        CHECK(ipf__get32(ip + 42) == 0x05060708 && sums_ok(ip));
        u[5] = 40; m = pkt(ip, 0x05060708, 0x0A400002, 17, u, 40);            /* other length: untouched */
        uint8_t g2[200]; memcpy(g2, ip, m); ipf_to_dc(&h, ip, m);
        CHECK(!memcmp(g2, ip, m) && h.voip_fixed == 3);
    }
    /* dc2k2: TCP to the DC, dport 5011, PSH+ACK, message type 1 gets the sender's address */
    {
        uint8_t ip[200], t2[60]; memset(t2, 0, sizeof t2);
        t2[0] = 0x13; t2[1] = 0x93; t2[2] = 0x13; t2[3] = 0x93; t2[12] = 0x50; t2[13] = 0x18;
        t2[20] = 1; t2[21] = 10; t2[22] = 0; t2[23] = 0; t2[24] = 5;          /* 40 payload bytes */
        size_t m = pkt(ip, 0xC0A80164, 0x0A400002, 6, t2, 60);
        ipf_to_dc(&h, ip, m);
        CHECK(ipf__get32(ip + 41) == 0xC0A80164 && sums_ok(ip) && h.k2_fixed == 1);
        t2[20] = 2; m = pkt(ip, 0xC0A80164, 0x0A400002, 6, t2, 60);           /* other message: untouched */
        ipf_to_dc(&h, ip, m); CHECK(ipf__get32(ip + 41) == 0x0A000005 && h.k2_fixed == 1);
        t2[20] = 1; t2[13] = 0x10; m = pkt(ip, 0xC0A80164, 0x0A400002, 6, t2, 60);   /* no PSH */
        ipf_to_dc(&h, ip, m); CHECK(h.k2_fixed == 1);
        t2[13] = 0x18; m = pkt(ip, 0xC0A80164, 0x0A400002, 6, t2, 20 + 25); /* 25 payload bytes: too short for the helper */
        ipf_to_dc(&h, ip, m); CHECK(h.k2_fixed == 1);
        m = pkt(ip, 0xC0A80164, 0x0A400002, 6, t2, 20 + 26);               /* 26: long enough */
        ipf_to_dc(&h, ip, m); CHECK(h.k2_fixed == 2);
    }

    /* dcdaytona (to the DC only) */
    {
        uint8_t ip[200], u[60]; memset(u, 0, sizeof u);
        u[0] = 0x2F; u[1] = 0x2F; u[2] = 0x2F; u[3] = 0x2F;               /* 12079 */
        /* A, n = 3, L = 36 (UDP length 40): sender at 33, our public address at 51 -> DC's address */
        u[4] = 0; u[5] = 40; u[8] = 0x20; u[11] = 0x25; u[12] = 3;
        h.public_ip = 0x51525354;
        ipf__put32(u + 22, 0x01020304); ipf__put32(u + 31, 0x51525354);    /* ip+42, ip+51 */
        size_t m = pkt(ip, 0x05060708, 0x0A400002, 17, u, 40);
        ipf_to_dc(&h, ip, m);
        CHECK(ipf__get32(ip + 33) == 0x05060708 && ipf__get32(ip + 42) == 0x01020304);
        CHECK(ipf__get32(ip + 51) == 0x0A400002 && sums_ok(ip) && h.daytona_fixed == 1);
        u[12] = 5; m = pkt(ip, 0x05060708, 0x0A400002, 17, u, 40);            /* n out of range: untouched */
        ipf_to_dc(&h, ip, m); CHECK(h.daytona_fixed == 1);
        /* B: L = 50 (UDP length 54), 20 2B 42 21: sender at 65 */
        memset(u + 8, 0, 52); u[5] = 54; u[8] = 0x20; u[9] = 0x2B; u[10] = 0x42; u[11] = 0x21;
        m = pkt(ip, 0x05060708, 0x0A400002, 17, u, 54);
        ipf_to_dc(&h, ip, m);
        CHECK(ipf__get32(ip + 65) == 0x05060708 && sums_ok(ip) && h.daytona_fixed == 2);
        m = pkt(ip, 0x0A400002, 0x05060708, 17, u, 54);                       /* from the DC: never changed */
        uint8_t g3[200]; memcpy(g3, ip, m);
        CHECK(ipf_packet(&h, ip, m, 7000) && !memcmp(g3 + 20, ip + 20, m - 20));
    }
    {   /* address swaps: AFO style (TCP, every port) and a rule with port and protocol */
        ipf_dnat_t d = { 0 };
        CHECK(ipf_dnat_line(&d, "63.251.242.131 46.101.91.123", 28));
        CHECK(ipf_dnat_line(&d, " 1.2.3.4\t5.6.7.8 27950 udp", 26));
        CHECK(!ipf_dnat_line(&d, "# comment", 9) && !ipf_dnat_line(&d, "1.2.3 4.5.6.7", 13) && !ipf_dnat_line(&d, "1.2.3.4", 7));
        CHECK(d.n == 2 && d.r[0].proto == 6 && d.r[0].port == 0 && d.r[1].proto == 17 && d.r[1].port == 27950);
        ipf_t g = { 0 }; g.dnat = &d;
        uint8_t ip[200], t[20] = { 0x0C, 0x80, 0x1F, 0x2C, 0, 0, 0, 0, 0, 0, 0, 0, 0x50, 0x10 };
        size_t m = pkt(ip, 0x0A400002, 0x3FFBF283, 6, t, 20);                 /* DC -> 63.251.242.131 */
        CHECK(ipf_packet(&g, ip, m, 1) && ipf__get32(ip + 16) == 0x2E655B7B && sums_ok(ip) && g.dnat_out == 1);
        m = pkt(ip, 0x2E655B7B, 0x0A400002, 6, t, 20);                        /* the answer comes "from" the old address */
        ipf_to_dc(&g, ip, m);
        CHECK(ipf__get32(ip + 12) == 0x3FFBF283 && sums_ok(ip) && g.dnat_in == 1);
        uint8_t u[12] = { 0x04, 0x00, 0x6D, 0x2E, 0, 12, 0, 0, 'g', 'e', 't', 's' };   /* UDP 1024 -> 27950 */
        m = pkt(ip, 0x0A400002, 0x01020304, 17, u, 12);
        CHECK(ipf_packet(&g, ip, m, 2) && ipf__get32(ip + 16) == 0x05060708 && sums_ok(ip));
        u[2] = 0x6D; u[3] = 0x2F;                                             /* another port: untouched */
        m = pkt(ip, 0x0A400002, 0x01020304, 17, u, 12);
        CHECK(ipf_packet(&g, ip, m, 3) && ipf__get32(ip + 16) == 0x01020304 && sums_ok(ip));
        m = pkt(ip, 0x0A400002, 0x01020304, 6, t, 20);                        /* TCP to the UDP rule's address: untouched */
        CHECK(ipf_packet(&g, ip, m, 4) && ipf__get32(ip + 16) == 0x01020304);
        uint8_t r2[12] = { 0x6D, 0x2E, 0x04, 0x00, 0, 12, 0, 0, 1, 2, 3, 4 };   /* answer from 5.6.7.8:27950 */
        m = pkt(ip, 0x05060708, 0x0A400002, 17, r2, 12);
        ipf_to_dc(&g, ip, m);
        CHECK(ipf__get32(ip + 12) == 0x01020304 && sums_ok(ip) && g.dnat_in == 2 && g.dnat_out == 2);
    }
    {   /* window clamp (the W5500 path): every TCP segment from the Dreamcast, checksum still right */
        ipf_t m = { 0 }; m.win_max = 8760;
        uint8_t ip[200];
        uint8_t a[20] = { 0x04, 0x01, 0x00, 0x50, 1, 2, 3, 4, 5, 6, 7, 8, 0x50, 0x10, 0xFF, 0xFF, 0, 0, 0, 0 };   /* ACK, window 65535 */
        size_t k = pkt(ip, 0xC0A86202, 0xC0A86201, 6, a, 20);
        CHECK(ipf_packet(&m, ip, k, 1) && (ip[20 + 14] << 8 | ip[20 + 15]) == 8760 && sums_ok(ip) && m.win_clamped == 1);
        uint8_t sy[24] = { 0x04, 0x01, 0x00, 0x50, 1, 2, 3, 4, 0, 0, 0, 0, 0x60, 0x02, 0xFF, 0xFF, 0, 0, 0, 0, 2, 4, 0x05, 0xB4 };   /* SYN */
        k = pkt(ip, 0xC0A86202, 0x08080808, 6, sy, 24);
        CHECK(ipf_packet(&m, ip, k, 1) && (ip[20 + 14] << 8 | ip[20 + 15]) == 8760 && sums_ok(ip) && m.win_clamped == 2);
        a[14] = 0x10; a[15] = 0x00;                                                          /* window 4096: kept */
        k = pkt(ip, 0xC0A86202, 0xC0A86201, 6, a, 20);
        ipf_packet(&m, ip, k, 1);
        CHECK((ip[20 + 14] << 8 | ip[20 + 15]) == 4096 && m.win_clamped == 2);
        a[14] = 0xFF; a[15] = 0xFF;                                                          /* off: kept */
        ipf_t off = { 0 };
        k = pkt(ip, 0xC0A86202, 0xC0A86201, 6, a, 20);
        ipf_packet(&off, ip, k, 1);
        CHECK((ip[20 + 14] << 8 | ip[20 + 15]) == 65535 && sums_ok(ip));
        /* many random windows and payloads: the in-place checksum always matches a full one */
        for (int r = 0; r < 2000; r++) {
            uint8_t d[60]; for (int i = 0; i < 60; i++) d[i] = (uint8_t)(rand());
            d[12] = 0x50; d[13] = 0x18;
            k = pkt(ip, 0xC0A86202, (uint32_t)rand(), 6, d, (size_t)(20 + r % 40));
            ipf_packet(&m, ip, k, 1);
            CHECK(sums_ok(ip) && (ip[20 + 14] << 8 | ip[20 + 15]) <= 8760);
        }
        printf("PASS window clamp: from the Dreamcast at most 8760, checksums right (2000 random segments)\n");
    }
    {   /* MSS clamp: SYNs only, checksum still right, smaller values and other options kept */
        ipf_t m = { 0 }; m.mss_max = 536;
        uint8_t ip[200];
        /* SYN with NOP, MSS 1460, SACK-permitted, window scale */
        uint8_t t[32] = { 0x13, 0x88, 0x6D, 0x3E, 1, 2, 3, 4, 0, 0, 0, 0, 0x80, 0x02, 0x20, 0x00, 0, 0, 0, 0,
                          1, 2, 4, 0x05, 0xB4, 4, 2, 3, 3, 7, 0, 0 };
        size_t k = pkt(ip, 0xC0A86202, 0x2E655B7B, 6, t, 32);
        CHECK(ipf_packet(&m, ip, k, 1) && (ip[20 + 23] << 8 | ip[20 + 24]) == 536 && sums_ok(ip) && m.mss_clamped == 1);
        CHECK(ip[20 + 25] == 4 && ip[20 + 27] == 3 && ip[20 + 29] == 7);                 /* SACK, wscale untouched */
        /* SYN-ACK to the Dreamcast */
        uint8_t sa[32]; memcpy(sa, t, 32); sa[13] = 0x12;
        k = pkt(ip, 0x2E655B7B, 0xC0A86202, 6, sa, 32);
        ipf_to_dc(&m, ip, k);
        CHECK((ip[20 + 23] << 8 | ip[20 + 24]) == 536 && sums_ok(ip) && m.mss_clamped == 2);
        /* already small: untouched */
        t[23] = 0x01; t[24] = 0x00;                                                         /* MSS 256 */
        k = pkt(ip, 0xC0A86202, 0x2E655B7B, 6, t, 32);
        ipf_packet(&m, ip, k, 1);
        CHECK((ip[20 + 23] << 8 | ip[20 + 24]) == 256 && m.mss_clamped == 2);
        /* not a SYN: untouched (data that looks like an option) */
        uint8_t d[32]; memcpy(d, t, 32); d[13] = 0x10; d[23] = 0x05; d[24] = 0xB4;
        k = pkt(ip, 0xC0A86202, 0x2E655B7B, 6, d, 32);
        ipf_packet(&m, ip, k, 1);
        CHECK((ip[20 + 23] << 8 | ip[20 + 24]) == 1460 && m.mss_clamped == 2);
        /* off: untouched */
        ipf_t off = { 0 };
        t[23] = 0x05; t[24] = 0xB4;
        k = pkt(ip, 0xC0A86202, 0x2E655B7B, 6, t, 32);
        ipf_packet(&off, ip, k, 1);
        CHECK((ip[20 + 23] << 8 | ip[20 + 24]) == 1460 && sums_ok(ip));
        /* a broken option length does not run off the header */
        t[21] = 2; t[22] = 0;                                                               /* kind 2, len 0 */
        k = pkt(ip, 0xC0A86202, 0x2E655B7B, 6, t, 32);
        CHECK(ipf_packet(&m, ip, k, 1) && m.mss_clamped == 2);
        printf("ipfilter: MSS clamp ok (SYN, SYN-ACK, checksums, small/none/off/broken)\n");
    }
    printf("ipfilter: ok (ip %u, ttl fixed %u, syn dropped %u)\n", h.ip_packets, h.ttl_fixed, h.syn_dropped);
    /* session guard: TCP to the Dreamcast only to ports it has sent from since the session began */
    {
        static uint8_t ports[IPF_PORT_BYTES];
        ipf_t from = { 0 }, to = { 0 };
        from.tcp_ports = to.tcp_ports = ports;
        uint8_t ip[80], l4[20];
        uint32_t dc = 0xC0A86202u, srv = 0x2E5F0101u;
        #define TCP(sp, dp, fl) (memset(l4, 0, 20), l4[0] = (uint8_t)((sp) >> 8), l4[1] = (uint8_t)(sp), \
                                 l4[2] = (uint8_t)((dp) >> 8), l4[3] = (uint8_t)(dp), l4[12] = 0x50, l4[13] = (fl))
        /* openMenu's connection on the W5500: port 1030 */
        TCP(1030, 80, 0x02); size_t n = pkt(ip, dc, srv, 6, l4, 20);
        CHECK(ipf_packet(&from, ip, n, 0));
        TCP(80, 1030, 0x12); n = pkt(ip, srv, dc, 6, l4, 20);
        CHECK(ipf_to_dc(&to, ip, n));
        /* a game's call starts: the session's ports start empty; openMenu's late answers are dropped */
        ipf_ports_clear(ports);
        TCP(80, 1030, 0x11); n = pkt(ip, srv, dc, 6, l4, 20);
        CHECK(!ipf_to_dc(&to, ip, n) && to.stray_dropped == 1);
        /* the game's own connection passes, also a connection to it (SYN only), and UDP is not touched */
        TCP(1031, 9090, 0x02); n = pkt(ip, dc, srv, 6, l4, 20);
        CHECK(ipf_packet(&from, ip, n, 0));
        TCP(9090, 1031, 0x12); n = pkt(ip, srv, dc, 6, l4, 20);
        CHECK(ipf_to_dc(&to, ip, n));
        TCP(4444, 7777, 0x02); n = pkt(ip, srv, dc, 6, l4, 20);
        CHECK(ipf_to_dc(&to, ip, n));
        TCP(4444, 7777, 0x10); n = pkt(ip, srv, dc, 6, l4, 20);
        CHECK(!ipf_to_dc(&to, ip, n) && to.stray_dropped == 2);
        TCP(53, 1030, 0); n = pkt(ip, srv, dc, 17, l4, 8);
        CHECK(ipf_to_dc(&to, ip, n));
        /* without the table nothing is dropped */
        ipf_t plain = { 0 };
        TCP(80, 1030, 0x11); n = pkt(ip, srv, dc, 6, l4, 20);
        CHECK(ipf_to_dc(&plain, ip, n));
        #undef TCP
        printf("session guard: %u stray TCP segments dropped\n", (unsigned)to.stray_dropped);
    }
    return 0;
}
