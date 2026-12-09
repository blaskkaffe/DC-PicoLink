/* The traffic log (tracelog_model.h): PPP frames out of serial bytes, the ring, readers, pcapng.
   gcc -O2 -Wall -o /tmp/t test_tracelog.c && /tmp/t [out.pcapng] */
#include <assert.h>
#include <stdlib.h>
#include "../tracelog_model.h"

static int checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* an HDLC frame as a peer sends it: flag, escaped bytes + FCS, flag */
static size_t hdlc(const uint8_t *p, size_t n, uint8_t *o, bool bad) {
    size_t k = 0; uint16_t f = 0xFFFF;
    o[k++] = 0x7E;
    uint8_t tmp[2000]; memcpy(tmp, p, n);
    for (size_t i = 0; i < n; i++) f = tl_fcs16(f, p[i]);
    f ^= 0xFFFF; if (bad) f ^= 1;
    tmp[n] = (uint8_t)f; tmp[n + 1] = (uint8_t)(f >> 8);
    for (size_t i = 0; i < n + 2; i++) {
        uint8_t c = tmp[i];
        if (c == 0x7E || c == 0x7D || c < 0x20) { o[k++] = 0x7D; o[k++] = c ^ 0x20; } else o[k++] = c;
    }
    o[k++] = 0x7E;
    return k;
}

static const uint8_t LCP_REQ[] = { 0xFF, 0x03, 0xC0, 0x21, 1, 7, 0, 10, 2, 6, 0, 0, 0, 0 };
static const uint8_t IPCP_ACK[] = { 0xFF, 0x03, 0x80, 0x21, 2, 3, 0, 16, 3, 6, 10, 202, 14, 117, 129, 6, 10, 202, 14, 118 };
static uint8_t udp[] = { 0x21,                                      /* PFC + ACFC: protocol 0x21 alone */
    0x45, 0, 0, 28, 0, 1, 0, 0, 64, 17, 0, 0, 10, 0, 0, 2, 1, 2, 3, 4,
    0x30, 0x39, 0, 123, 0, 8, 0, 0 };

static uint8_t mem[1 << 16];

int main(int argc, char **argv) {
    tlog_t t;
    uint8_t buf[TL_SNAP + 64], o[4096], s[8192];
    char line[200];
    tl_rec_t r;

    /* 1: a call as the bytes come: AT chat, then PPP frames, in pieces of every size */
    for (size_t piece = 1; piece <= 64; piece = piece * 2 + 1) {
        tlog_init(&t, mem, sizeof mem);
        size_t n = 0;
        memcpy(s + n, "ATDT555\r", 8); n += 8;
        n += hdlc(LCP_REQ, sizeof LCP_REQ, s + n, false);
        n += hdlc(udp, sizeof udp, s + n, false);
        n += hdlc(udp, sizeof udp, s + n, true);             /* a frame hit by noise */
        uint64_t now = 1000;
        for (size_t i = 0; i < n; i += piece) {
            tlog_serial(&t, false, true, now, s + i, n - i < piece ? n - i : piece);
            now += 50;
        }
        tlog_serial(&t, false, false, now, (const uint8_t *)"\r\nCONNECT 33600\r\n", 17);
        tl_cur_t c = { 0 };
        CHECK(tlog_next(&t, &c, &r, buf, sizeof buf, 0));
        CHECK(r.ifc == TL_IF_TEXT && (r.flags & TL_FROM_DC) && r.len == 8 && !memcmp(buf, "ATDT555\r", 8));
        CHECK(tlog_next(&t, &c, &r, buf, sizeof buf, 0));
        CHECK(r.ifc == TL_IF_PPP && r.len == sizeof LCP_REQ && !memcmp(buf, LCP_REQ, sizeof LCP_REQ) && !(r.flags & TL_BAD_FCS));
        tlog_line(&r, buf, 0, line, sizeof line);
        CHECK(strstr(line, "ppp DC> LCP Configure-Request id 7"));
        CHECK(tlog_next(&t, &c, &r, buf, sizeof buf, 0));
        CHECK(r.ifc == TL_IF_PPP && r.len == sizeof udp && !memcmp(buf, udp, sizeof udp) && !(r.flags & TL_BAD_FCS));
        tlog_line(&r, buf, 0, line, sizeof line);
        CHECK(strstr(line, "UDP 10.0.0.2:12345 > 1.2.3.4:123"));
        CHECK(tlog_next(&t, &c, &r, buf, sizeof buf, 0));
        CHECK(r.ifc == TL_IF_PPP && (r.flags & TL_BAD_FCS));
        tlog_line(&r, buf, 0, line, sizeof line);
        CHECK(strstr(line, "(BAD FCS)"));
        CHECK(tlog_next(&t, &c, &r, buf, sizeof buf, 0));
        CHECK(r.ifc == TL_IF_TEXT && !(r.flags & TL_FROM_DC) && r.len == 17);
        tlog_line(&r, buf, 0, line, sizeof line);
        CHECK(strstr(line, "text >DC \\r\\nCONNECT 33600\\r\\n"));
        CHECK(!tlog_next(&t, &c, &r, buf, sizeof buf, 0));
        CHECK(t.frames == 3 && t.fcs_bad == 1);
    }

    /* 2: IPCP shows the addresses; the box's own direction decodes on its own */
    tlog_init(&t, mem, sizeof mem);
    size_t n = hdlc(IPCP_ACK, sizeof IPCP_ACK, s, false);
    tlog_serial(&t, false, true, 5, s, 3);                    /* half a frame from the DC ... */
    tlog_serial(&t, false, false, 6, s, n);                   /* ... a whole one to it */
    tlog_serial(&t, false, true, 7, s + 3, n - 3);
    tl_cur_t c = { 0 };
    CHECK(tlog_next(&t, &c, &r, buf, sizeof buf, 0) && !(r.flags & TL_FROM_DC));
    tlog_line(&r, buf, 0, line, sizeof line);
    CHECK(strstr(line, "IPCP Configure-Ack id 3 addr 10.202.14.117 dns 10.202.14.118"));
    CHECK(tlog_next(&t, &c, &r, buf, sizeof buf, 0) && (r.flags & TL_FROM_DC) && r.len == sizeof IPCP_ACK && r.t_us == 5);

    /* 3: raw bytes join while they come close together, in one direction, up to TL_RAW_MAX */
    tlog_init(&t, mem, sizeof mem);
    t.raw = true;
    uint8_t z[600]; for (int i = 0; i < 600; i++) z[i] = (uint8_t)('a' + i % 26);
    for (int i = 0; i < 300; i++) tlog_serial(&t, false, true, 100 + (uint64_t)i, z + i, 1);
    tlog_serial(&t, false, false, 500, (const uint8_t *)"OK", 2);
    tlog_serial(&t, false, false, 500 + TL_JOIN_US, (const uint8_t *)"!", 1);
    c = (tl_cur_t){ 0 };
    int rec = 0; size_t got = 0;
    while (tlog_next(&t, &c, &r, buf, sizeof buf, 0)) {
        if (r.ifc == TL_IF_SERIAL && (r.flags & TL_FROM_DC)) { CHECK(!memcmp(buf, z + got, r.len)); got += r.len; }
        rec++;
    }
    CHECK(got == 300 && rec == 4);
    { tl_rec_t rr = { .len = 9, .ifc = TL_IF_SERIAL, .flags = TL_FROM_DC }; char ln[100];
      tlog_line(&rr, (const uint8_t *)"Booting\r\n", 0, ln, sizeof ln); CHECK(strstr(ln, "serial DC> Booting\\r\\n"));
      rr.len = 4; tlog_line(&rr, (const uint8_t *)"\x7e\xff\x03\xc0", 0, ln, sizeof ln); CHECK(strstr(ln, "7eff03c0")); }                             /* 256 + 44 from the DC, "OK", "!" later */
    /* a reader does not take the newest raw record while bytes may still join it */
    tlog_init(&t, mem, sizeof mem); t.raw = true;
    tlog_serial(&t, false, true, 1000, z, 5);
    c = (tl_cur_t){ 0 };
    CHECK(!tlog_next(&t, &c, &r, buf, sizeof buf, 1000 + 10));
    tlog_serial(&t, false, true, 1010, z + 5, 5);
    CHECK(tlog_next(&t, &c, &r, buf, sizeof buf, 1010 + TL_JOIN_US) && r.len == 10);

    /* 4: a small ring: the oldest go, a slow reader skips to what is left, data stays whole across the wrap */
    static uint8_t small[3000];
    tlog_init(&t, small, sizeof small);
    tl_cur_t slow = { 0 }, fast = { 0 };
    uint32_t want = 0; int skips = 0;
    for (uint32_t i = 0; i < 2000; i++) {
        uint8_t p[300]; size_t len = 20 + (i * 37) % 260;
        for (size_t k = 0; k < len; k++) p[k] = (uint8_t)(i + k);
        CHECK(tlog_add(&t, TL_IF_W5500, TL_FROM_DC, i, p, len));
        CHECK(t.tail - t.head <= sizeof small);
        CHECK(tlog_next(&t, &fast, &r, buf, sizeof buf, 0) && r.idx == i && r.len == len && !memcmp(buf, p, len));
        if (i % 50 == 49) {                                    /* the slow one reads now and then */
            while (tlog_next(&t, &slow, &r, buf, sizeof buf, 0)) {
                if (r.idx != want) skips++;
                CHECK(r.idx >= want);
                size_t l2 = 20 + (r.idx * 37) % 260;
                CHECK(r.len == l2);
                for (size_t k = 0; k < l2; k++) CHECK(buf[k] == (uint8_t)(r.idx + k));
                want = r.idx + 1;
            }
        }
    }
    CHECK(skips > 0 && t.evicted > 0 && t.next == 2000);
    /* a joined record that gets dropped while room is made for its own bytes */
    tlog_init(&t, small, 260); t.raw = true;
    tlog_serial(&t, false, true, 1, z, 200);
    tlog_serial(&t, false, true, 2, z, 50);                    /* 216 + 50: the record itself must go */
    c = (tl_cur_t){ 0 };
    CHECK(tlog_next(&t, &c, &r, buf, sizeof buf, 0) && r.len == 50 && t.tail - t.head <= 260 && !tlog_next(&t, &c, &r, buf, sizeof buf, 0));
    { uint32_t nx = t.next; uint64_t tl = t.tail;
      CHECK(!tlog_add(&t, TL_IF_W5500, 0, 0, z, 300) && t.next == nx && t.tail == tl); }   /* never fits: refused, ring unchanged */

    /* 5: pcapng: header blocks, then one EPB per record; every block's two lengths agree */
    tlog_init(&t, mem, sizeof mem); t.raw = true;
    n = 0;
    memcpy(s, "ATZ\r", 4); n = 4;
    n += hdlc(LCP_REQ, sizeof LCP_REQ, s + n, false);
    n += hdlc(udp, sizeof udp, s + n, true);
    tlog_serial(&t, false, true, 1733000000000000ull, s, n);
    uint8_t eth[60] = { 0xff,0xff,0xff,0xff,0xff,0xff, 2,0x44,0x43,0x84,0x52,0, 0x08,0x06, 0,1, 8,0, 6,4, 0,1 };
    tlog_add(&t, TL_IF_W5500, 0, 1733000000000100ull, eth, sizeof eth);
    static uint8_t file[1 << 16]; size_t fl = tlog_pcapng_head(file, "DC-PicoLink test");
    c = (tl_cur_t){ 0 };
    int recs = 0;
    while (tlog_next(&t, &c, &r, buf, sizeof buf, 0)) { fl += tlog_pcapng_epb(file + fl, &r, buf); recs++; }
    CHECK(recs == 4);                                          /* raw (the AT text is in it), LCP, UDP (bad FCS), Ethernet */
    size_t at = 0; int shb = 0, idb = 0, epb = 0, ppp_in = 0, bad_fcs = 0;
    while (at < fl) {
        uint32_t ty, len, len2;
        memcpy(&ty, file + at, 4); memcpy(&len, file + at + 4, 4);
        CHECK(len % 4 == 0 && len >= 12 && at + len <= fl);
        memcpy(&len2, file + at + len - 4, 4);
        CHECK(len == len2);
        if (ty == 0x0A0D0D0A) { uint32_t bom; memcpy(&bom, file + at + 8, 4); CHECK(bom == 0x1A2B3C4D); shb++; }
        else if (ty == 1) idb++;
        else if (ty == 6) {
            uint32_t ifc, cl, ol, fl2 = 0;
            memcpy(&ifc, file + at + 8, 4); memcpy(&cl, file + at + 20, 4); memcpy(&ol, file + at + 24, 4);
            CHECK(ifc < TL_IFS && cl <= ol);
            size_t op = at + 28 + ((cl + 3) & ~3u);
            uint16_t code, olen; memcpy(&code, file + op, 2); memcpy(&olen, file + op + 2, 2);
            CHECK(code == 2 && olen == 4);
            memcpy(&fl2, file + op + 4, 4);
            if (ifc == TL_IF_PPP) {
                CHECK(file[at + 28] == 0);                     /* direction byte: received by the box */
                ppp_in++;
                if (fl2 & (1u << 24)) bad_fcs++;
            }
            CHECK((fl2 & 3) == ((ifc == TL_IF_W5500) ? 2u : 1u));
            epb++;
        } else CHECK(0);
        at += len;
    }
    CHECK(at == fl && shb == 1 && idb == TL_IFS && epb == 4 && ppp_in == 2 && bad_fcs == 1);
    if (argc > 1) { FILE *f = fopen(argv[1], "wb"); fwrite(file, 1, fl, f); fclose(f); }

    /* 6: a record longer than TL_SNAP is cut and marked */
    static uint8_t big[3000];
    tlog_init(&t, mem, sizeof mem);
    tlog_add(&t, TL_IF_BBA, TL_FROM_DC, 0, big, sizeof big);
    c = (tl_cur_t){ 0 };
    CHECK(tlog_next(&t, &c, &r, buf, sizeof buf, 0) && r.len == TL_SNAP && (r.flags & TL_CUT));
    size_t el = tlog_pcapng_epb(o, &r, buf);
    uint32_t ol; memcpy(&ol, o + 24, 4);
    CHECK(el <= TL_SNAP + 64 && ol == TL_SNAP + 1);

    printf("tracelog: all ok (%d checks)\n", checks);
    return 0;
}
