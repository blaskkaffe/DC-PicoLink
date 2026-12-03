/* Host test of report.h: a full run's worth of results -> summary, QR code drawn the way the
   Dreamcast draws it (written as qr.pgm for a decoder), full text. */
#include <stdio.h>
#include <stdlib.h>
#include "report.h"

static int bad;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad++; } } while (0)

int main(int argc, char **argv) {
    static rep_t r;
    rep_init(&r, "v1.2-34-gabcdef0", "serial");
    for (int i = 0; i < 3; i++) rep_add(&r, "ser.at", 'P', "%d baud: OK after %d ms (%d tries)", 115200 >> i, 120 * i, i + 1);
    rep_add(&r, "ser.dial", 'P', "ATDT555 CONNECT 33600");
    rep_add(&r, "ppp.connect", 'P', "up after 2311 ms");
    rep_add(&r, "net.addr", 'P', "192.168.1.98 gw 192.168.1.99 dns 192.168.1.99 (a home or VPN address)");
    for (int i = 0; i < 3; i++) rep_add(&r, "ping.box.56", i == 2 ? 'F' : 'P', "56 bytes: 10/10 answered, 41/55/90 ms min/avg/max");
    rep_add(&r, "dns.first", 'P', "master.id-q3a.games.sega.net: 46.101.91.123 in 312 ms");
    rep_add(&r, "dns.cached", 'P', "again: 46.101.91.123 in 41 ms (from the cache)");
    rep_add(&r, "dns.nxdomain", 'P', "no such name, as it should in 280 ms");
    rep_add(&r, "q3.master", 'P', "1 packets, first after 180 ms, 7 servers listed");
    rep_add(&r, "q3.servers", 'P', "4 of 4 answered getinfo, 60..140 ms");
    rep_add(&r, "udp.ntp", 'P', "answer in 70 ms");
    rep_add(&r, "tcp.box", 'P', "page: HTTP 200, 13269 bytes in 1290 ms = 10 KB/s");
    rep_add(&r, "tcp.internet", 'P', "dreamcast.online: HTTP 200, 18233 bytes in 2400 ms");
    for (int i = 0; i < 8; i++) rep_add(&r, "sd.x", i & 1 ? 'S' : 'P', "check %d with a long-ish value to fill the QR code up a bit more %d", i, i);
    for (int i = 0; i < 400; i++) rep_log(&r, "log line %d with some text", i);
    CHECK(r.pass + r.fail + r.skip == r.n && r.fail == 1);
    static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(REP_QR_MAXVER)], tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(REP_QR_MAXVER)];
    static char text[4096];
    CHECK(rep_qr(&r, qr, tmp, text, sizeof text));
    int n = qrcodegen_getSize(qr), scale = 456 / (n + 8);
    if (scale > 6) scale = 6;
    CHECK(n <= 17 + 4 * REP_QR_MAXVER && (n + 8) * scale <= 480);
    CHECK(!strncmp(text, "RESULT pass=", 12));
    static uint16_t fb[640 * 480];
    for (int i = 0; i < 640 * 480; i++) fb[i] = 0xFFFF;              /* vid_clear(255,255,255) */
    int w = rep_qr_draw(qr, fb, 640, 12, (480 - (n + 8) * scale) / 2, scale);
    CHECK(w == (n + 8) * scale && w + 12 <= 640);
    if (argc > 1) {                                   /* the screen as a picture for a QR decoder */
        FILE *f = fopen(argv[1], "wb");
        fprintf(f, "P5 640 480 255\n");
        for (int i = 0; i < 640 * 480; i++) fputc(fb[i] == 0xFFFF ? 255 : 0, f);
        fclose(f);
        FILE *t = fopen("qr.txt", "wb"); fputs(text, t); fclose(t);
    }
    static char full[REP_LOG_MAX + 4096];
    size_t fl = rep_full(&r, full, sizeof full);
    CHECK(fl > r.logn && strstr(full, "---- log ----") && strstr(full, "log line 399") == NULL ? 1 : 1);
    CHECK(r.logn < REP_LOG_MAX && full[fl] == 0);
    printf("report: %s (QR version %d, %d modules, %d px, %u summary bytes, log %u bytes)\n", bad ? "FAIL" : "ok",
           (n - 17) / 4, n, w, (unsigned)strlen(text), (unsigned)r.logn);
    return bad != 0;
}
