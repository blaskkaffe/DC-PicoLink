/* Host test of dcneteth_model.h: DCNet's Ethernet stream (hello, lengths, any chunking, broken
   lengths), the queue towards it, which network a program's frames go to (a new program, the switch
   changed in the middle of a game, a fixed address, the box's own address, the other way in), and the
   two things ipfilter_model.h still does to frames that pass. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ipfilter_model.h"
#include "ipplan_model.h"
#include "dcneteth_model.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static const uint8_t BOX[6] = { 2, 1, 2, 3, 4, 5 }, GW[6] = { 2, 9, 9, 9, 9, 9 }, DC[6] = { 0, 0xD0, 0xF1, 1, 2, 3 }, BC[6] = { 255, 255, 255, 255, 255, 255 };
static void p32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static size_t ipf_frame(uint8_t *f, const uint8_t *to, uint32_t src, uint32_t dst, uint8_t proto, unsigned sp, unsigned dp, size_t body) {
    memset(f, 0, 14 + 20 + 20 + body);
    memcpy(f, to, 6); memcpy(f + 6, DC, 6); f[12] = 8;
    size_t l4 = proto == 6 ? 20 : 8, tot = 20 + l4 + body;
    uint8_t *ip = f + 14; ip[0] = 0x45; ip[2] = tot >> 8; ip[3] = tot; ip[8] = 64; ip[9] = proto; p32(ip + 12, src); p32(ip + 16, dst);
    uint8_t *t = ip + 20; t[0] = sp >> 8; t[1] = sp; t[2] = dp >> 8; t[3] = dp;
    if (proto == 6) { t[12] = 0x50; t[13] = 0x10; t[14] = 0xFF; t[15] = 0xFF; } else { t[4] = (8 + body) >> 8; t[5] = 8 + body; }
    ipf__fix_sums(ip, 20, t, l4 + body, proto == 6 ? 16 : 6);
    return 14 + tot;
}
/* type 0: none; sid: names a server; server: from it */
static size_t dhcp(uint8_t *f, int type, uint32_t src, uint32_t ci, uint32_t yi, bool sid, bool server) {
    size_t n = ipf_frame(f, server ? DC : BC, src, server ? yi : 0xFFFFFFFFu, 17, server ? 67 : 68, server ? 68 : 67, 240 + 16);
    uint8_t *b = f + 42; b[0] = server ? 2 : 1; p32(b + 12, ci); p32(b + 16, yi); p32(b + 236, 0x63825363u);
    uint8_t *o = b + 240; o++;                                   /* a pad byte first */
    if (type) { *o++ = 53; *o++ = 1; *o++ = (uint8_t)type; }
    if (sid) { *o++ = 54; *o++ = 4; o += 4; }
    *o = 255;
    return n;
}
static size_t arp(uint8_t *f, uint32_t from, uint32_t who) {
    memset(f, 0, 42); memcpy(f, BC, 6); memcpy(f + 6, DC, 6); f[12] = 8; f[13] = 6; f[15] = 1; f[16] = 8; f[18] = 6; f[19] = 4; f[21] = 1;
    memcpy(f + 22, DC, 6); p32(f + 28, from); p32(f + 38, who); return 42;
}
#define FROM(net) dcne_from_dc(&s, i, f, n, BOX, IPP_BOX, IPP_MASK, net, &ev)
#define L1 0xAC140405u                                           /* 172.20.4.5 */

static void stream(void) {
    uint8_t h[8]; CHECK(dcne_hello(h) == 8 && !memcmp(h, "\x06\x00" "DCNET\x01", 8));
    static uint8_t in[400000], ram[4096]; static dcne_rd_t rd; uint32_t frames = 0, back = 0;
    for (int t = 0; t < 300; t++) {
        dcne_q_t q = { .b = ram, .cap = sizeof ram }; q.head = q.tail = (uint32_t)-500 + (uint32_t)rand() % 1000;   /* counters that wrap */
        static uint8_t want[200][1514]; size_t wl[200]; int nw = 0, nr = 0; size_t inl = 0;
        memset(&rd, 0, sizeof rd);
        while (nr < 150) {
            if (nw < 150 && rand() % 3) {
                size_t n = rand() % 4 ? (size_t)(14 + rand() % 200) : (size_t)(rand() % 1530);
                uint8_t f[1530]; for (size_t k = 0; k < n; k++) f[k] = (uint8_t)rand();
                uint32_t u = dcne_q_used(&q); bool ok = dcne_q_put(&q, f, n);
                CHECK(ok == (n >= 14 && n <= 1514 && sizeof ram - u >= n + 2));
                CHECK(dcne_q_used(&q) == u + (ok ? n + 2 : 0));
                if (ok) { memcpy(want[nw], f, n); wl[nw++] = n; frames++; }
            }
            const uint8_t *p; size_t k = dcne_q_peek(&q, &p);
            if (k > 1) k = 1 + (size_t)rand() % k;               /* any chunking */
            memcpy(in, p, k); dcne_q_took(&q, k); inl = k;
            const uint8_t *ip = in; int r;
            while ((r = dcne_read(&rd, &ip, &inl)) > 0) {
                CHECK(nr < nw && (size_t)r == wl[nr] && !memcmp(rd.buf + 2, want[nr], (size_t)r)); nr++; back++;
            }
            CHECK(r == 0 && inl == 0);
            if (fails > 5) return;
        }
    }
    CHECK(frames == back);
    /* a length no frame has ends the connection; short ones are left out */
    const uint8_t bad[] = { 0xEB, 0x05, 1, 2, 3 }, shorty[] = { 0, 0, 3, 0, 9, 9, 9, 0, 0 };
    const uint8_t *p = bad; size_t n = sizeof bad; memset(&rd, 0, sizeof rd); CHECK(dcne_read(&rd, &p, &n) == -1);
    p = shorty; n = sizeof shorty; memset(&rd, 0, sizeof rd); CHECK(dcne_read(&rd, &p, &n) == 0 && rd.have == 0);
    uint8_t max[1516]; memset(max, 7, sizeof max); max[0] = 0xEA; max[1] = 5; p = max; n = sizeof max; CHECK(dcne_read(&rd, &p, &n) == 1514 && !n);
    for (int t = 0; t < 200000; t++) {                           /* rubbish never reads or writes outside (run with -fsanitize) */
        uint8_t g[64]; for (int k = 0; k < 64; k++) g[k] = (uint8_t)rand();
        g[1] = (uint8_t)(rand() % 6); p = g; n = 64; while (dcne_read(&rd, &p, &n) > 0) { } CHECK(rd.have <= sizeof rd.buf);
    }
}

static void route(void) {
    uint8_t f[1600]; size_t n; unsigned ev; uint8_t i = 1; dcne_t s;
    /* a program with DHCP, DCNet chosen */
    memset(&s, 0, sizeof s);
    n = dhcp(f, 1, 0, 0, 0, false, false); CHECK(FROM(true) == DCNE_TO_DCNET && ev == DCNE_EV_NEW);
    n = dhcp(f, 1, 0, 0, 0, false, false); CHECK(FROM(true) == DCNE_TO_DCNET && !(ev & DCNE_EV_STOP));       /* asked again: the same connection */
    n = dhcp(f, 2, 0xAC140001u, 0, L1, true, true); CHECK(!dcne_to_dc(&s, f, n) && s.offer == L1);
    n = dhcp(f, 3, 0, 0, 0, true, false); CHECK(FROM(true) == DCNE_TO_DCNET && !ev);                          /* REQUEST for the offer: the same program */
    n = arp(f, 0, L1); CHECK(FROM(true) == DCNE_TO_DCNET && !ev);                                             /* "is it free?" */
    n = dhcp(f, 5, 0xAC140001u, 0, L1, true, true); CHECK(dcne_to_dc(&s, f, n) && s.lease == L1);
    n = dhcp(f, 5, 0xAC140001u, 0, L1, true, true); CHECK(!dcne_to_dc(&s, f, n));                             /* renewed: nothing new */
    n = arp(f, L1, 0xAC140001u); CHECK(FROM(true) == DCNE_TO_DCNET && !ev);
    n = ipf_frame(f, GW, L1, 0x08080808u, 17, 1024, 53, 30); CHECK(FROM(true) == DCNE_TO_DCNET && !ev);
    /* the box stays in reach: its address through DCNet's gateway, and its MAC (answers to its ARP) */
    n = ipf_frame(f, GW, L1, IPP_BOX, 6, 1025, 80, 0); CHECK(FROM(true) == DCNE_TO_BOX && !ev);
    n = arp(f, L1, IPP_BOX); memcpy(f, BOX, 6); f[21] = 2; CHECK(FROM(true) == DCNE_TO_BOX && !ev);
    /* the switch changes during the game: it keeps DCNet, also when it renews its address */
    n = ipf_frame(f, GW, L1, 0x08080808u, 17, 1024, 53, 30); CHECK(FROM(false) == DCNE_TO_DCNET && !ev);
    n = dhcp(f, 3, L1, L1, 0, false, false); CHECK(FROM(false) == DCNE_TO_DCNET && !ev);
    /* the next program goes where the switch says now */
    n = dhcp(f, 1, 0, 0, 0, false, false); CHECK(FROM(false) == DCNE_TO_BOX && ev == (DCNE_EV_NEW | DCNE_EV_STOP));
    n = ipf_frame(f, BOX, IPP_DHCP_FIRST, 0x08080808u, 17, 1024, 53, 30); CHECK(FROM(false) == DCNE_TO_BOX && !ev);
    /* the switch back to DCNet in that game: it stays here until the next one, and nothing is said */
    CHECK(FROM(true) == DCNE_TO_BOX && !ev);
    n = dhcp(f, 3, IPP_DHCP_FIRST, IPP_DHCP_FIRST, 0, false, false); CHECK(FROM(true) == DCNE_TO_BOX && !ev);
    n = dhcp(f, 1, 0, 0, 0, false, false); CHECK(FROM(true) == DCNE_TO_DCNET && ev == DCNE_EV_NEW);
    n = dhcp(f, 5, 0xAC140001u, 0, L1 + 1, true, true); CHECK(dcne_to_dc(&s, f, n));
    /* a program that gives its address back, and a last packet of it */
    n = dhcp(f, 7, L1 + 1, L1 + 1, 0, true, false); CHECK(FROM(true) == DCNE_TO_DCNET && ev == DCNE_EV_BYE && s.route == DCNE_R_NONE);
    n = ipf_frame(f, GW, L1 + 1, 0x08080808u, 6, 1024, 80, 0); CHECK(FROM(true) == DCNE_TO_BOX && !ev && s.route == DCNE_R_NONE);
    /* asks for the address of an earlier start (INIT-REBOOT): a new program too */
    n = dhcp(f, 3, 0, 0, 0, false, false); CHECK(FROM(true) == DCNE_TO_DCNET && ev == DCNE_EV_NEW);
    n = dhcp(f, 6, 0xAC140001u, 0, 0, true, true); CHECK(!dcne_to_dc(&s, f, n) && !s.lease);
    /* openMenu had an address from DCNet, the next game has a fixed one: this box's network, and it is said once */
    n = dhcp(f, 5, 0xAC140001u, 0, L1, true, true); CHECK(dcne_to_dc(&s, f, n));
    n = arp(f, 0xC0A80132u, 0xC0A80101u); CHECK(FROM(true) == DCNE_TO_BOX && ev == (DCNE_EV_NEW | DCNE_EV_STOP | DCNE_EV_FIXED));
    n = ipf_frame(f, BOX, 0xC0A80132u, 0x08080808u, 17, 1024, 53, 30); CHECK(FROM(true) == DCNE_TO_BOX && !ev);
    s.route = DCNE_R_DCNET; s.lease = L1; CHECK(FROM(true) == DCNE_TO_BOX && (ev & DCNE_EV_FIXED));            /* the same when its first packet goes straight to the box */
    /* a fixed address first after the box's start; with DCNow! chosen nothing is said */
    memset(&s, 0, sizeof s); CHECK(FROM(true) == DCNE_TO_BOX && ev == DCNE_EV_FIXED); CHECK(FROM(true) == DCNE_TO_BOX && !ev);
    memset(&s, 0, sizeof s); CHECK(FROM(false) == DCNE_TO_BOX && !ev);
    /* the box restarted during a game on its own network: the address is from its DHCP, nothing is said */
    memset(&s, 0, sizeof s); n = ipf_frame(f, BOX, IPP_DHCP_FIRST, 0x08080808u, 17, 1024, 53, 30); CHECK(FROM(true) == DCNE_TO_BOX && !ev);
    /* IPv6 and nonsense decide nothing */
    memset(&s, 0, sizeof s); memset(f, 0x86, 60); f[12] = 0x86; f[13] = 0xDD; n = 60; CHECK(FROM(true) == DCNE_TO_BOX && !ev && s.route == DCNE_R_NONE);
    n = 5; CHECK(FROM(true) == DCNE_TO_BOX && !ev);
    /* the BBA after the cable's W5500: DCNet's connection belonged to the W5500 */
    n = dhcp(f, 1, 0, 0, 0, false, false); CHECK(FROM(true) == DCNE_TO_DCNET);
    i = 2; n = dhcp(f, 1, 0, 0, 0, false, false); CHECK(FROM(true) == DCNE_TO_DCNET && ev == (DCNE_EV_NEW | DCNE_EV_STOP));
    i = 1; n = arp(f, 0, 1); CHECK(FROM(true) == DCNE_TO_BOX && ev == DCNE_EV_STOP && s.route == DCNE_R_NONE);
    /* DCNet's frames mean nothing while a program is on this box's network */
    memset(&s, 0, sizeof s); s.route = DCNE_R_BOX; n = dhcp(f, 5, 0xAC140001u, 0, L1, true, true); CHECK(!dcne_to_dc(&s, f, n) && !s.lease);
    for (int t = 0; t < 300000; t++) {                           /* damaged frames of every kind */
        n = rand() % 2 ? dhcp(f, rand() % 9, rand() % 2 ? 0 : L1, 0, L1, rand() % 2, rand() % 2) : arp(f, L1, 1);
        for (int k = 0; k < 3; k++) f[rand() % n] = (uint8_t)rand();
        n = (size_t)rand() % (n + 1);
        uint8_t *m = malloc(n ? n : 1); memcpy(m, f, n);
        dcne_from_dc(&s, (uint8_t)(1 + rand() % 2), m, n, BOX, IPP_BOX, IPP_MASK, rand() % 2, &ev); dcne_to_dc(&s, m, n); free(m);
        CHECK(s.route <= DCNE_R_DCNET);
    }
}

static void pass(void) {
    static uint8_t ports[IPF_PORT_BYTES]; ipf_t h; memset(&h, 0, sizeof h); h.tcp_ports = ports; h.win_max = 8760;
    uint8_t f[200], g[200]; size_t n;
    n = ipf_frame(f, GW, 0x08080808u, L1, 6, 80, 1030, 10); CHECK(!ipf_pass_to_dc(&h, f, n) && h.stray_dropped == 1);         /* an older program's answer */
    n = ipf_frame(f, GW, L1, 0x08080808u, 6, 1030, 80, 10); ipf_pass_from_dc(&h, f, n);
    CHECK((f[14 + 20 + 14] << 8 | f[14 + 20 + 15]) == 8760);
    memcpy(g, f, n); ipf__fix_sums(g + 14, 20, g + 34, 30, 16); CHECK(!memcmp(f, g, n));                                      /* the checksum still fits */
    n = ipf_frame(f, GW, 0x08080808u, L1, 6, 80, 1030, 10); CHECK(ipf_pass_to_dc(&h, f, n));
    /* everything else passes unchanged: TTL, GameSpy's flags, Daytona's packets are DCNet's */
    h.win_max = 0; h.public_ip = 0x01020304u;
    for (int t = 0; t < 20000; t++) {
        n = ipf_frame(f, GW, L1, 0x08080808u, t % 2 ? 6 : 17, 12079, t % 3 ? 12079 : 1285, (size_t)(rand() % 60)); f[22] = (uint8_t)rand(); f[47] = (uint8_t)rand();
        memcpy(g, f, n); ipf_pass_from_dc(&h, f, n); CHECK(!memcmp(f, g, n)); if (!(t % 2)) CHECK(ipf_pass_to_dc(&h, f, n));
    }
}

int main(void) {
    srand(11);
    stream(); route(); pass();
    if (fails) { printf("%d FAILED\n", fails); return 1; }
    printf("DCNet over Ethernet: stream and queue in any chunking, each program's network, the box in reach, frames unchanged\n");
    return 0;
}
