/*
 * Host test of the ESP32's DCNet connection (esp32/main/dcnet.c itself) with real sockets and threads
 * against a made-up DCNet on 127.0.0.x: discovery and pings (UDP 7655), the Ethernet service (TCP 7655,
 * with a DHCP server behind it) and the modem service (TCP 7654). What a Dreamcast does on the way:
 * programs that start one after the other, the two ways in, a call in the middle, a line that breaks,
 * a queue that is full, no DCNet at all. Run by ../run-dcnet-test.sh.
 */
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <pthread.h>
#include <signal.h>
#include "freertos/FreeRTOS.h"
#include "lwip/sockets.h"
#include <netdb.h>
#include "dcnet_model.h"
#include "dcneteth_model.h"
#include "ipplan_model.h"
#include "app.h"

static int fails, verbose;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: %s ", __LINE__, #c); printf(" " __VA_ARGS__); printf("\n"); fails++; } } while (0)

/* ---- the box around dcnet.c ---- */
uint8_t nvs_dcnet = 0; int nvs_writes;
static volatile int64_t skip_us;
static int64_t real_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000; }
int64_t esp_timer_get_time(void) { return real_us() + skip_us; }
static pthread_mutex_t logm = PTHREAD_MUTEX_INITIALIZER; static char logt[1 << 18]; static size_t logn;
void say_line(const char *f, ...) {
    char l[300]; va_list a; va_start(a, f); int n = vsnprintf(l, sizeof l, f, a); va_end(a);
    pthread_mutex_lock(&logm);
    if (verbose) printf("  [box] %s\n", l);
    if (logn + (size_t)n + 2 < sizeof logt) { memcpy(logt + logn, l, (size_t)n); logn += (size_t)n; logt[logn++] = '\n'; logt[logn] = 0; }
    pthread_mutex_unlock(&logm);
}
static int said(const char *w) { pthread_mutex_lock(&logm); int k = 0; for (const char *p = logt; (p = strstr(p, w)); p++) k++; pthread_mutex_unlock(&logm); return k; }
static void log_new(void) { pthread_mutex_lock(&logm); logn = 0; logt[0] = 0; pthread_mutex_unlock(&logm); }
bool tcp_ok_here(const char *who) { (void)who; return true; }
void *ext_alloc(size_t n) { return calloc(1, n); }
static volatile int on_if = 1;
bool dc_eth_is_active(void) { return on_if == 1; }
bool wired_dc_active(void) { return on_if == 2; }
static volatile bool no_dns;
int test_getaddrinfo(const char *n, const char *s, const struct addrinfo *h, struct addrinfo **r) {
    if (strcmp(n, DCNET_HOST)) { printf("FAIL: asked for %s\n", n); exit(1); }
    return no_dns ? EAI_AGAIN : getaddrinfo("127.0.0.1", s, h, r);
}
static void ms_(int ms) { struct timespec s = { ms / 1000, (long)(ms % 1000) * 1000000L }; nanosleep(&s, NULL); }
#define WAIT(c, ms) ({ int64_t t0_ = real_us(); while (!(c) && real_us() - t0_ < (ms) * 1000LL) ms_(2); (c); })

/* ---- frames ---- */
static const uint8_t BOX[6] = { 2, 1, 2, 3, 4, 5 }, GW[6] = { 2, 9, 9, 9, 9, 9 }, DC[6] = { 0, 0xD0, 0xF1, 1, 2, 3 };
#define LEASE 0xAC140405u
static void p32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static size_t udp(uint8_t *f, const uint8_t *to, uint32_t src, uint32_t dst, unsigned sp, unsigned dp, size_t body) {
    memset(f, 0, 42 + body); memcpy(f, to, 6); memcpy(f + 6, DC, 6); f[12] = 8;
    size_t tot = 28 + body; f[14] = 0x45; f[16] = tot >> 8; f[17] = tot; f[22] = 64; f[23] = 17; p32(f + 26, src); p32(f + 30, dst);
    f[34] = sp >> 8; f[35] = sp; f[36] = dp >> 8; f[37] = dp; f[38] = (8 + body) >> 8; f[39] = 8 + body;
    return 42 + body;
}
static size_t dhcp(uint8_t *f, int type, uint32_t src, uint32_t ci, uint32_t yi, bool server) {
    size_t n = udp(f, server ? DC : (const uint8_t *)"\xff\xff\xff\xff\xff\xff", src, 0xFFFFFFFFu, server ? 67 : 68, server ? 68 : 67, 260);
    uint8_t *b = f + 42; b[0] = server ? 2 : 1; p32(b + 12, ci); p32(b + 16, yi); p32(b + 236, 0x63825363u);
    b[240] = 53; b[241] = 1; b[242] = (uint8_t)type; b[243] = 54; b[244] = 4; p32(b + 245, 0xAC140001u); b[249] = 255;
    if (type == 1) b[243] = 255;
    return n;
}
/* a numbered frame of any size: where it is lost or changed shows */
static size_t numbered(uint8_t *f, const uint8_t *to, uint32_t src, uint32_t dst, uint32_t no, unsigned seed) {
    size_t body = 4 + seed * 7919u % 1469u, n = udp(f, to, src, dst, 5000, 5001, body);
    p32(f + 42, no); for (size_t i = 4; i < body; i++) f[42 + i] = (uint8_t)(no * 31 + i * 7 + (i % 5 ? 0 : 0x7E));
    return n;
}
static bool is_no(const uint8_t *f, size_t n, uint32_t *no) {
    if (n < 46 || f[23] != 17 || f[34] != 5000 >> 8 || f[35] != (uint8_t)5000) return false;
    *no = dcne__32(f + 42);
    for (size_t i = 4; i < n - 42; i++) if (f[42 + i] != (uint8_t)(*no * 31 + i * 7 + (i % 5 ? 0 : 0x7E))) { CHECK(0, "frame %u changed", *no); break; }
    return true;
}

/* ---- the made-up DCNet ---- */
static volatile bool ap_up = true, ap_mute;       /* mute: connects, never reads (a full line) */
static volatile int ap_fd = -1, ap_conns, ap_bytes_bad;
static volatile uint32_t ap_disc, ap_req, ap_rel, ap_nos, ap_last, ap_lost;
static uint8_t arx[1 << 16]; static volatile size_t arx_n;
static pthread_mutex_t apw = PTHREAD_MUTEX_INITIALIZER;
static void ap_send(int fd, const uint8_t *f, size_t n) {
    uint8_t h[1600]; h[0] = (uint8_t)n; h[1] = (uint8_t)(n >> 8); memcpy(h + 2, f, n); n += 2;
    pthread_mutex_lock(&apw);
    for (size_t o = 0; o < n; ) { size_t c = 1 + (size_t)rand() % 700; if (c > n - o) c = n - o; ssize_t k = send(fd, h + o, c, MSG_NOSIGNAL); if (k <= 0) break; o += (size_t)k; }
    pthread_mutex_unlock(&apw);
}
static void *ap_eth(void *a) {
    int fd = (int)(intptr_t)a; uint8_t b[3000], f[1600]; dcne_rd_t *r = calloc(1, sizeof *r);
    uint8_t h[8]; size_t got = 0; while (got < 8) { ssize_t k = recv(fd, h + got, 8 - got, 0); if (k <= 0) break; got += (size_t)k; }
    if (memcmp(h, "\x06\x00" "DCNET\x01", 8)) { CHECK(0, "no hello"); ap_bytes_bad++; }
    for (;;) {
        while (ap_mute) ms_(5);
        ssize_t k = recv(fd, b, 1 + (size_t)rand() % sizeof b, 0);
        if (k <= 0) break;
        const uint8_t *p = b; size_t n = (size_t)k; int len;
        while ((len = dcne_read(r, &p, &n)) > 0) {
            const uint8_t *e = r->buf + 2; dcne_dhcp_t d; uint32_t no;
            if (dcne_dhcp(e, (size_t)len, &d) && !d.from_server) {
                if (d.type == 1) { ap_disc++; ap_send(fd, f, dhcp(f, 2, 0xAC140001u, 0, LEASE, true)); }
                if (d.type == 3) { ap_req++; ap_send(fd, f, dhcp(f, 5, 0xAC140001u, 0, LEASE, true)); }
                if (d.type == 7) ap_rel++;
            } else if (is_no(e, (size_t)len, &no)) { if (ap_nos && no <= ap_last) CHECK(0, "frame %u after %u", no, ap_last); if (no != ap_last + 1) ap_lost++; ap_last = no; ap_nos++; }
        }
        if (len < 0) ap_bytes_bad++;
    }
    if (ap_fd == fd) ap_fd = -1;
    close(fd); free(r); return NULL;
}
static void *ap_ppp(void *a) {
    int fd = (int)(intptr_t)a; ssize_t k; uint8_t b[600];
    send(fd, "~AB~~C~", 7, MSG_NOSIGNAL);
    while ((k = recv(fd, b, sizeof b, 0)) > 0) { memcpy(arx + arx_n, b, (size_t)k); arx_n += (size_t)k; send(fd, b, (size_t)k, MSG_NOSIGNAL); }
    close(fd); return NULL;
}
typedef struct { int port; void *(*fn)(void *); } srv_t;
static void *ap_srv(void *a) {
    srv_t *s = a; int l = socket(AF_INET, SOCK_STREAM, 0), one = 1; setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in me = { .sin_family = AF_INET, .sin_port = htons((uint16_t)s->port), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(l, (void *)&me, sizeof me) || listen(l, 8)) { perror("bind"); exit(2); }
    for (;;) {
        int c = accept(l, NULL, NULL); if (c < 0) continue;
        if (!ap_up) { struct linger x = { 1, 0 }; setsockopt(c, SOL_SOCKET, SO_LINGER, &x, sizeof x); close(c); continue; }
        if (s->fn == ap_eth) { ap_conns++; ap_fd = c; }
        pthread_t t; pthread_create(&t, NULL, s->fn, (void *)(intptr_t)c); pthread_detach(t);
    }
    return NULL;
}
/* two access points: "slow" (127.0.0.1, 30 ms) and "fast" (127.0.0.2) */
static void *ap_disco(void *a) {
    const char *me_ip = a; bool slow = !strcmp(me_ip, "127.0.0.1");
    int s = socket(AF_INET, SOCK_DGRAM, 0); struct sockaddr_in me = { .sin_family = AF_INET, .sin_port = htons(DCNET_DISCO) }, from;
    inet_pton(AF_INET, me_ip, &me.sin_addr); if (bind(s, (void *)&me, sizeof me)) { perror("bind udp"); exit(2); }
    for (;;) {
        uint8_t b[64]; socklen_t fl = sizeof from; ssize_t k = recvfrom(s, b, sizeof b, 0, (void *)&from, &fl);
        if (k < 5 || !ap_up) continue;
        if (b[4] == 3) { const uint8_t r[] = { 1, 0xC0, 0x15, 0xDC, 3, 127, 0, 0, 1, 4, 's', 'l', 'o', 'w', 127, 0, 0, 2, 4, 'f', 'a', 's', 't' }; sendto(s, r, sizeof r, 0, (void *)&from, fl); }
        if (b[4] == 1 && k == 13) { if (slow) ms_(30); b[4] = 2; sendto(s, b, 13, 0, (void *)&from, fl); }
    }
    return NULL;
}

/* ---- the Dreamcast ---- */
static volatile uint32_t dc_offer, dc_ack, dc_nos, dc_last; static volatile int dc_full, dc_if; static volatile bool dc_stuck;
static bool dc_in(int i, const uint8_t *f, size_t n) {
    if (dc_stuck) return false;
    static int row; if (dc_full && row < 4 && rand() % 100 < dc_full) { row++; return false; }   /* no room a few times in a row */
    row = 0;
    dcne_dhcp_t d; uint32_t no;
    if (dcne_dhcp(f, n, &d) && d.from_server) { if (d.type == 2) dc_offer++; if (d.type == 5) dc_ack++; }
    else if (is_no(f, n, &no)) { CHECK(no == dc_last + 1, "to the Dreamcast: %u after %u", no, dc_last); dc_last = no; dc_nos++; }
    dc_if = i;
    return true;
}
static bool dc_in1(const uint8_t *f, size_t n) { return dc_in(1, f, n); }
static bool dc_in2(const uint8_t *f, size_t n) { return dc_in(2, f, n); }
static bool send_f(int i, const uint8_t *f, size_t n) { on_if = i; return dcnet_eth_frame(i, f, n, BOX); }
/* a program starts: DHCP to the end */
static bool program(int i, int wait_ms) {
    uint8_t f[1600]; uint32_t o0 = dc_offer, a0 = dc_ack;
    if (!send_f(i, f, dhcp(f, 1, 0, 0, 0, false))) return false;
    if (!WAIT(dc_offer != o0, wait_ms)) return false;
    send_f(i, f, dhcp(f, 3, 0, 0, 0, false));
    return WAIT(dc_ack != a0, wait_ms) && dc_if == i;
}
static void *dc_many(void *a) {
    uint32_t n = (uint32_t)(intptr_t)a; uint8_t f[1600];
    for (uint32_t k = 1; k <= n; k++) { CHECK(send_f(1, f, numbered(f, GW, LEASE, 0xAC140001u, k, (unsigned)rand()))); if (k % 4 == 0) ms_(1); }
    return NULL;
}
static void *ap_many(void *a) {
    uint32_t n = (uint32_t)(intptr_t)a; uint8_t f[1600];
    for (uint32_t k = 1; k <= n; k++) ap_send(ap_fd, f, numbered(f, DC, 0xAC140001u, LEASE, k, (unsigned)rand()));
    return NULL;
}
static uint8_t prx[4096]; static volatile size_t prx_n; static volatile int call_over;
static size_t ppp_out(const void *p, size_t n) { memcpy(prx + prx_n, p, n); prx_n += n; return n; }
static void ppp_done(void) { call_over++; }

int main(int argc, char **argv) {
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    signal(SIGPIPE, SIG_IGN); srand(5); setvbuf(stdout, NULL, _IOLBF, 0);
    static srv_t eth = { DCNE_PORT, ap_eth }, ppp = { DCNET_PORT, ap_ppp };
    pthread_t t, t2; pthread_create(&t, NULL, ap_srv, &eth); pthread_create(&t, NULL, ap_srv, &ppp);
    pthread_create(&t, NULL, ap_disco, "127.0.0.1"); pthread_create(&t, NULL, ap_disco, "127.0.0.2");
    uint8_t f[1600]; char js[1400]; size_t n;
    dcnet_eth_port(1, dc_in1); dcnet_eth_port(2, dc_in2);
    CHECK(!dcnet_eth_frame(1, f, dhcp(f, 1, 0, 0, 0, false), BOX));       /* before the start: this box's */
    dcnet_start(); ms_(50);

    /* DCNow! chosen: nothing goes to DCNet */
    CHECK(!program(1, 100) && ap_conns == 0 && !dcnet_eth_on(1));
    /* DCNet: the next program gets its address there; the closest access point; the question it asked before the connection was up is not lost */
    dcnet_select(true, "test"); CHECK(nvs_dcnet == DCNET_ALWAYS);
    CHECK(program(1, 3000), "conns %d disc %u", ap_conns, ap_disc);
    CHECK(ap_conns == 1 && ap_disc == 1 && ap_req == 1 && dcnet_eth_on(1) && !dcnet_eth_on(2) && dcnet_eth_ip() == htonl(LEASE));
    CHECK(said("access point fast") == 1 && said("connected to fast port 7655 (W5500)") == 1 && said("the Dreamcast got 172.20.4.5 (W5500)") == 1);
    dcnet_info_json(js, sizeof js); CHECK(strstr(js, "\"eth\":1,\"eth_up\":true,\"eth_ip\":\"172.20.4.5\"") && strstr(js, "\"err\":\"\"}"), "%s", js);
    /* this box itself stays in reach */
    CHECK(!send_f(1, f, udp(f, GW, LEASE, IPP_BOX, 1024, 80, 10)));
    CHECK(!send_f(1, f, udp(f, BOX, LEASE, 0xAC140001u, 1024, 80, 10)));

    /* many frames of every size, both ways at once, with a port that is often full */
    dc_full = 40;
    pthread_create(&t, NULL, dc_many, (void *)4000); pthread_create(&t2, NULL, ap_many, (void *)1500);
    pthread_join(t, NULL); pthread_join(t2, NULL);
    WAIT(ap_last == 4000 && dc_nos == 1500, 20000);
    CHECK(dc_nos == 1500, "%u of 1500 reached the Dreamcast", dc_nos); CHECK(ap_nos + 0 > 3500, "%u of 4000 reached DCNet, %u gaps", ap_nos, ap_lost);
    uint32_t reached = ap_nos;
    dc_full = 0;

    /* the switch changed during the game: it goes on; the next program is on this box's network and the connection is closed */
    dcnet_select(false, "test");
    CHECK(send_f(1, f, numbered(f, GW, LEASE, 0xAC140001u, 5000, 3)) && WAIT(ap_last == 5000, 1000));
    CHECK(!send_f(1, f, dhcp(f, 1, 0, 0, 0, false)) && WAIT(ap_fd < 0, 1000) && !dcnet_eth_on(1) && !dcnet_eth_ip());
    dcnet_select(true, "test");
    ap_nos = 0; ap_last = 0; dc_last = 0;
    CHECK(program(1, 3000) && ap_conns == 2 && said("access point fast") == 1);        /* the access point is still known: no second look */
    /* another program right after it: the same connection */
    CHECK(program(1, 1000) && ap_conns == 2);

    /* the line does not take anything: whole frames are dropped, and after it the stream still fits */
    ap_mute = true;
    for (uint32_t k = 1; k <= 6000; k++) send_f(1, f, numbered(f, GW, LEASE, 0xAC140001u, k, 1200));
    ap_mute = false; ms_(500); ap_nos = 1;
    CHECK(send_f(1, f, numbered(f, GW, LEASE, 0xAC140001u, 7000, 5)) && WAIT(ap_last == 7000, 5000) && !ap_bytes_bad);
    /* a Dreamcast that takes nothing for long: frames are lost, the box does not hang, then it goes on */
    dc_stuck = true; for (int k = 0; k < 5; k++) ap_send(ap_fd, f, dhcp(f, 5, 0xAC140001u, 0, LEASE, true)); ms_(700); dc_stuck = false;
    ap_send(ap_fd, f, numbered(f, DC, 0xAC140001u, LEASE, 1, 9)); CHECK(WAIT(dc_last == 1, 1000));

    /* the access point goes away: said, not hammered, and the game connects again */
    log_new(); ap_up = false; shutdown(ap_fd, SHUT_RDWR);
    CHECK(WAIT(said("the access point ended the connection") == 1, 1000));
    int c0 = ap_conns;
    for (int k = 0; k < 50; k++) { CHECK(send_f(1, f, numbered(f, GW, LEASE, 0xAC140001u, 8000 + k, 2))); ms_(4); }
    CHECK(ap_conns == c0 && dcnet_eth_on(1));
    for (int k = 0; k < 3; k++) { skip_us += 3100000; send_f(1, f, numbered(f, GW, LEASE, 0xAC140001u, 8100 + k, 2)); ms_(1300); }   /* it takes the connection and ends it at once */
    dcnet_info_json(js, sizeof js); CHECK(strstr(js, "\"err\":\"the ") && strstr(js, "\"eth_up\":false"), "%s", js);
    CHECK(said("DCNet:") == 1, "%d lines", said("DCNet:"));                             /* only the first is said */
    ap_up = true; skip_us += 16000000; ap_nos = 0;
    send_f(1, f, numbered(f, GW, LEASE, 0xAC140001u, 8200, 2)); CHECK(WAIT(ap_last == 8200, 4000) && dcnet_eth_on(1));
    CHECK(program(1, 3000) && said("connected again to fast") == 1);
    CHECK((dcnet_info_json(js, sizeof js), strstr(js, "\"err\":\"\"}")) != NULL, "%s", js);

    /* damaged lengths from the other end */
    log_new(); send(ap_fd, "\xff\xff", 2, MSG_NOSIGNAL); CHECK(WAIT(said("damaged data") == 1, 1000));
    skip_us += 3100000; CHECK(program(1, 3000));

    /* a call: the Ethernet connection ends, the bytes pass, afterwards Ethernet again */
    log_new(); dc_last = 0;
    CHECK(dcnet_call("1234567", ppp_out, ppp_done) && dcnet_active() && !dcnet_eth_on(1) && WAIT(ap_fd < 0, 1000));
    dcnet_from_dc((const uint8_t *)"~hello~", 7);
    CHECK(WAIT(prx_n >= 15, 4000)); CHECK(prx_n == 15 && !memcmp(prx, "~~AB~~C~~hello~", 15), "%zu %.*s", prx_n, (int)prx_n, prx);
    CHECK(arx_n == 7 && !memcmp(arx, "~hello~", 7) && said("connected to fast port 7654") == 1);
    CHECK(send_f(1, f, dhcp(f, 1, 0, 0, 0, false)));                                   /* nothing of it reaches DCNet during the call */
    ms_(150); CHECK(ap_fd < 0);
    dcnet_hangup(); CHECK(WAIT(call_over == 1 && !dcnet_active(), 1000));
    CHECK(program(1, 3000));

    /* the other way in: its question is not lost while the first connection closes */
    int c1 = ap_conns; CHECK(program(2, 3000) && ap_conns == c1 + 1 && dcnet_eth_on(2) && !dcnet_eth_on(1) && said("(Broadband Adapter)") >= 2);
    for (int k = 0; k < 30; k++) { int i = 1 + k % 2; CHECK(program(i, 3000), "round %d", k); }
    CHECK(program(2, 3000));
    /* its cable is out */
    dcnet_eth_gone(1); CHECK(dcnet_eth_on(2)); dcnet_eth_gone(2); CHECK(!dcnet_eth_on(2) && WAIT(ap_fd < 0, 1000));

    /* the program gives its address back: DCNet hears it, then the connection ends */
    CHECK(program(1, 3000)); uint32_t r0 = ap_rel;
    CHECK(send_f(1, f, dhcp(f, 7, LEASE, LEASE, 0, false)) && WAIT(ap_rel == r0 + 1 && ap_fd < 0, 1000));
    /* a program with a fixed address: this box's network, and it is said */
    log_new(); CHECK(program(1, 3000));
    CHECK(!send_f(1, f, udp(f, BOX, 0xC0A80132u, 0x08080808u, 1024, 53, 20)) && WAIT(ap_fd < 0, 1000) && said("fixed address") == 1);
    dcnet_info_json(js, sizeof js); CHECK(strstr(js, "\"fixed\":true") && strstr(js, "\"eth\":0"), "%s", js);
    CHECK(program(1, 3000)); dcnet_info_json(js, sizeof js); CHECK(strstr(js, "\"fixed\":false"));

    /* off for five minutes, then the game goes on */
    skip_us += 301000000; CHECK(WAIT(ap_fd < 0, 1000) && dcnet_eth_on(1)); ap_nos = 0;
    CHECK(send_f(1, f, numbered(f, GW, LEASE, 0xAC140001u, 9000, 2)) && WAIT(ap_last == 9000, 3000));

    /* the test program's choice: for a while, the setting stays */
    dcnet_select(false, "test"); int w = nvs_writes; CHECK(!dcnet_selected());
    dcnet_try(60); CHECK(dcnet_selected() && dcnet_mode() == DCNET_ALWAYS && program(1, 3000));
    dcnet_try(0); CHECK(!dcnet_selected() && !send_f(1, f, dhcp(f, 1, 0, 0, 0, false)));
    dcnet_try(60); skip_us += 61000000; CHECK(!dcnet_selected() && nvs_writes == w && nvs_dcnet == DCNET_OFF);

    /* no Internet: a game's questions go nowhere, the box says why once, a call gets its end */
    log_new(); dcnet_select(true, "test"); no_dns = true; skip_us += 1900000000LL;
    for (int k = 0; k < 4; k++) { CHECK(send_f(1, f, dhcp(f, 1, 0, 0, 0, false))); ms_(60); skip_us += 3100000; }
    CHECK(said("no access point found") == 1, "%d", said("no access point found"));
    call_over = 0; CHECK(dcnet_call("1", ppp_out, ppp_done) && WAIT(call_over == 1, 2000) && !dcnet_active());
    no_dns = false; skip_us += 16000000; CHECK(program(1, 3000));
    CHECK(!ap_bytes_bad);

    (void)n;
    if (fails) { printf("%d FAILED\n", fails); return 1; }
    printf("DCNet connection: %d Ethernet connections, %u + 1500 frames both ways, calls, lost lines, both ways in\n", ap_conns, reached);
    return 0;
}
