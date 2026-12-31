/*
 * DCNet: the call goes to one of flyinghead's DCNet access points instead of our own PPP
 * server, as DreamPi's netlink.py + dcnet.rpi do it (../../firmware/dcnet_model.h):
 * find the closest access point, then pass the modem bytes unchanged over TCP. The access
 * point runs PPP itself (Dreamcast ISP settings: any user name, password "password").
 *
 * Used by the USB modem (usbmodem.c) and by the serial cable's modem emulation (ppp_srv.c).
 * One task does the connecting and the TCP -> Dreamcast direction; bytes from the
 * Dreamcast are sent from the caller's task (dcnet_from_dc).
 *
 * A Dreamcast on Ethernet (the cable's W5500, a Broadband Adapter in the wired port) goes to the same
 * access points with whole Ethernet frames (../../firmware/dcneteth_model.h): dc_eth.c and wired.c hand
 * every frame from it to dcnet_eth_frame(), which keeps the ones that are DCNet's. The same task
 * connects and takes the frames back; a small one sends, so neither port's own task ever waits for
 * the Internet. One Dreamcast uses one way at a time: a call ends the Ethernet connection.
 */
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "nvs.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "dcnet_model.h"
#include "dcneteth_model.h"
#include "ipplan_model.h"
#include "app.h"

static SemaphoreHandle_t lk;
static TaskHandle_t task_h;
static int mode = DCNET_PREFIX;
static bool star69 = false;                   /* the *69 prefix is gone (2026-12-17); kept for the status JSON */
static volatile int sock = -1;
static volatile bool want, hang;              /* a call is asked for / the Dreamcast side ended it */
static volatile bool active;
static char number[32];
static dcnet_out_t out_fn;
static dcnet_done_t done_fn;
static uint8_t early[1024]; static size_t early_n;    /* from the Dreamcast before the connection is up */
static bool tilde;
static char ap_name[32] = "";
static struct { uint32_t calls, connected, failed, to_ap, to_dc; } cnt;

#define say say_line

static uint64_t now_ms(void) { return (uint64_t)(esp_timer_get_time() / 1000); }
static uint32_t now32(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* dccheck's DCNet step: DCNet chosen for some seconds without touching the setting; it ends by itself,
   so a test that breaks off leaves nothing behind */
static volatile uint32_t try_at, try_ms;
static bool trying(void) { return try_ms && now32() - try_at < try_ms; }
void dcnet_try(unsigned s) {
    if (s > 600) s = 600;
    try_ms = 0; try_at = now32(); try_ms = s * 1000u;
    if (s) say("Network: DCNet for %u s (the test program)", s);
    else say("Network: the test of DCNet is over, %s again", dcnet_selected() ? "DCNet" : "DCNow!");
}

int dcnet_mode(void) { return trying() ? DCNET_ALWAYS : mode; }
void dcnet_set_mode(int m) {
    if (m < DCNET_OFF || m > DCNET_ALWAYS) return;
    mode = m;
    if (m == DCNET_PREFIX) m = mode = DCNET_OFF;      /* no *69 prefix any more */
    nvs_handle_t h;
    if (nvs_open("dcl", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "dcnet", (uint8_t)m); nvs_set_u8(h, "dcnet_pre", star69); nvs_commit(h); nvs_close(h); }
}

/* The network switch: DCNow! (this box's own PPP, VPN, Netlink; the default) or DCNet for every
   dial-up call, whatever number the Dreamcast dials, and every program on Ethernet that asks for an
   address. It is the same setting as `mode`: DCNet
   selected = ALWAYS; DCNow! selected = OFF. (A *69 prefix that sent single calls to DCNet with
   DCNow! selected was removed with its checkbox, 2026-12-17: the switch alone decides.) A call in
   progress keeps its network. */
bool dcnet_selected(void) { return dcnet_mode() == DCNET_ALWAYS; }
bool dcnet_star69(void) { return star69; }
void dcnet_select(bool dcnet, const char *who) {
    bool was = dcnet_selected();
    try_ms = 0;
    dcnet_set_mode(dcnet ? DCNET_ALWAYS : DCNET_OFF);
    if (was != dcnet) say("Network: %s selected (%s); a call or game that runs now keeps its network", dcnet ? "DCNet" : "DCNow!", who);
}
void dcnet_set_star69(bool on) { (void)on; }      /* removed (2026-12-17) */
bool dcnet_active(void) { return active; }

static bool resolve(const char *host, uint32_t *ip) {
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) return false;
    *ip = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(res);
    return true;
}

/* the last access point found: Ethernet games wait for DHCP while it is looked for, so it is kept a while */
static uint32_t ap_ip; static uint32_t ap_at;
#define AP_KEEP_MS (30u * 60000u)

/* the closest access point (lowest of up to 3 pings each within 1 s); 0 when none answered */
static uint32_t best_ap(void) {
    uint32_t disco;
    ap_ip = 0;
    if (!resolve(DCNET_HOST, &disco)) return 0;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return 0;
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(DCNET_DISCO), .sin_addr.s_addr = disco };
    static uint8_t b[600];                                  /* this task only: not on its stack */
    static uint32_t ip[DCNET_MAX_AP]; static char name[DCNET_MAX_AP][32]; int n = 0;
    int sum[DCNET_MAX_AP] = { 0 }, got[DCNET_MAX_AP] = { 0 };
    sendto(s, b, dcnet_disco_query(b), 0, (struct sockaddr *)&to, sizeof to);
    uint64_t t0 = now_ms();
    while (now_ms() - t0 < 1000) {
        struct timeval tv = { .tv_sec = 0, .tv_usec = 100000 };
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        struct sockaddr_in from; socklen_t fl = sizeof from;
        int r = recvfrom(s, b, sizeof b, 0, (struct sockaddr *)&from, &fl);
        if (r <= 0) continue;
        if (!dcnet_magic_ok(b, (size_t)r)) continue;
        if (b[4] == 3 && !n) {
            n = dcnet_disco_answer(b, (size_t)r, ip, name, DCNET_MAX_AP);
            if (n == 1) break;
            for (int i = 0; i < n; i++) {
                struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(DCNET_DISCO), .sin_addr.s_addr = ip[i] };
                sendto(s, b, dcnet_ping(b, now_ms()), 0, (struct sockaddr *)&a, sizeof a);
            }
        } else if (b[4] == 2 && r == 13) {
            uint64_t sent; memcpy(&sent, b + 5, 8);
            bool done = false;
            for (int i = 0; i < n; i++) if (ip[i] == from.sin_addr.s_addr) {
                sum[i] += (int)(now_ms() - sent);
                if (++got[i] == 3) done = true;
                else { struct sockaddr_in a = from; sendto(s, b, dcnet_ping(b, now_ms()), 0, (struct sockaddr *)&a, sizeof a); }
            }
            if (done) break;
        }
    }
    close(s);
    int best = -1, bp = 1 << 30;
    for (int i = 0; i < n; i++) if (got[i] && sum[i] / got[i] < bp) { bp = sum[i] / got[i]; best = i; }
    if (best < 0 && n == 1) best = 0;
    if (best < 0) return 0;
    strlcpy(ap_name, name[best], sizeof ap_name);
    if (got[best]) say("DCNet: access point %s (%d ms)", ap_name, bp);
    else say("DCNet: access point %s", ap_name);
    ap_ip = ip[best]; ap_at = now32();
    return ip[best];
}
/* the access point to connect to: the closest, else the one behind the service's name; 0 = none */
static uint32_t find_ap(bool keep) {
    if (keep && ap_ip && now32() - ap_at < AP_KEEP_MS) return ap_ip;
    uint32_t ip = best_ap();
    if (!ip && resolve(DCNET_HOST, &ip)) strlcpy(ap_name, DCNET_HOST, sizeof ap_name);
    return ip;
}

/* up to 8 s for the connection; stop() ends it early. -1 = none */
static int connect_to(uint32_t ip, uint16_t port, bool (*stop)(void)) {
    if (!tcp_ok_here("DCNet")) return -1;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, fl | O_NONBLOCK);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = ip };
    bool up = connect(s, (struct sockaddr *)&a, sizeof a) == 0;
    if (!up && errno == EINPROGRESS)
        for (uint32_t t0 = now32(); !up && !stop() && now32() - t0 < 8000; ) {
            fd_set ws; FD_ZERO(&ws); FD_SET(s, &ws);
            struct timeval tv = { .tv_sec = 0, .tv_usec = 100000 };
            if (select(s + 1, NULL, &ws, NULL, &tv) <= 0) continue;
            int e = 0; socklen_t el = sizeof e;
            if (getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &el) != 0 || e) break;
            up = true;
        }
    if (!up) { close(s); return -1; }
    fcntl(s, F_SETFL, fl);
    struct timeval tv = { .tv_sec = 1 };
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return s;
}

static void end_call(const char *why) {
    xSemaphoreTake(lk, portMAX_DELAY);
    if (sock >= 0) { close(sock); sock = -1; }
    bool was = active;
    active = false;
    dcnet_done_t d = done_fn;
    xSemaphoreGive(lk);
    if (was) { say("DCNet: %s", why); if (d) d(); }
}

/* ---------- Ethernet ---------- */
#define ETH_Q      16384u                     /* frames waiting for the Internet: 10 of the longest */
#define ETH_QUIET  (5u * 60000u)              /* nothing from the Dreamcast for this long: it is off; it connects again when it sends */
enum { E_IDLE, E_WANT, E_OPEN };
static SemaphoreHandle_t elk;                 /* which network the program has (es), est, writing to the queue */
static SemaphoreHandle_t slk;                 /* the connection, reading from the queue; taken after elk */
static TaskHandle_t tx_h;
static dcne_t es;
static dcne_q_t eq = { .cap = ETH_Q };
static dcne_rd_t erd;
static volatile int est;
static volatile uint32_t egen;                /* +1: what is open (or on its way) belongs to an earlier program */
static uint32_t my_gen;                       /* the task's */
static int esock = -1; static uint32_t esock_gen;
static volatile bool ebye, efixed;
static volatile uint32_t edc_ms, efail_ms; static volatile int efails;
static dcnet_eth_out_t eout[3];
static struct { uint32_t connected, failed, to_ap, to_dc, drop_ap, drop_dc; } ecnt;
static char err[64];                          /* why the last try failed, for the page */
static const char *way(int iface) { return iface == 2 ? "Broadband Adapter" : "W5500"; }

/* elk held: the connection is of no use to the program that runs now */
static void eth_drop(void) {
    xSemaphoreTake(slk, portMAX_DELAY);
    dcne_q_reset(&eq);
    egen++;
    xSemaphoreGive(slk);
    est = E_IDLE; ebye = false; efails = 0;
}

void dcnet_eth_port(int iface, dcnet_eth_out_t out) { eout[iface] = out; }

/* a frame from the Dreamcast; true = it is DCNet's (the caller drops it), false = this box's */
bool dcnet_eth_frame(int iface, const uint8_t *f, size_t n, const uint8_t mac[6]) {
    if (!elk) return false;
    unsigned ev; bool poke = false, send_now = false;
    xSemaphoreTake(elk, portMAX_DELAY);
    int to = dcne_from_dc(&es, (uint8_t)iface, f, n, mac, IPP_BOX, IPP_MASK, dcnet_selected(), &ev);
    if (ev & DCNE_EV_STOP) eth_drop();
    if (ev & (DCNE_EV_NEW | DCNE_EV_FIXED)) efixed = (ev & DCNE_EV_FIXED) != 0;
    if (to == DCNE_TO_DCNET && !active) {                       /* during a call the Dreamcast is not here */
        uint32_t t = now32();
        edc_ms = t;
        if (ev & DCNE_EV_NEW) ebye = false;                     /* the next program takes the connection over */
        if (est == E_IDLE && !(ev & DCNE_EV_BYE) && (!efails || t - efail_ms >= (efails < 4 ? 3000u : 15000u))) {
            if (!eq.b) eq.b = ext_alloc(ETH_Q);
            if (eq.b) { est = E_WANT; poke = true; }
        }
        if (est != E_IDLE && dcne_q_put(&eq, f, n)) send_now = est == E_OPEN;
        else ecnt.drop_ap++;
        if (ev & DCNE_EV_BYE) ebye = true;
    }
    xSemaphoreGive(elk);
    if (ev & DCNE_EV_FIXED) say("DCNet: this program has a fixed address, and DCNet gives addresses itself: it goes through DCNow! (choose DHCP / automatic in the game for DCNet)");
    if (poke) xTaskNotifyGive(task_h);
    if (send_now) xTaskNotifyGive(tx_h);
    return to == DCNE_TO_DCNET;
}
/* the wired port's cable is out: the Dreamcast is gone */
void dcnet_eth_gone(int iface) {
    if (!elk) return;
    xSemaphoreTake(elk, portMAX_DELAY);
    if (es.iface == iface) {
        if (es.route == DCNE_R_DCNET) eth_drop();
        es.route = DCNE_R_NONE; dcne__forget(&es); efixed = false;
    }
    xSemaphoreGive(elk);
}
/* the program on this way in is on DCNet; its address there (network order, 0 = none yet) */
bool dcnet_eth_on(int iface) { return es.route == DCNE_R_DCNET && es.iface == iface; }
uint32_t dcnet_eth_ip(void) { return es.route == DCNE_R_DCNET ? htonl(es.lease) : 0; }

/* the queue to the access point. Its stack is in PSRAM: it only sends on a connection that is up */
static void eth_tx_task(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            int k = 0; bool full = false;
            xSemaphoreTake(slk, portMAX_DELAY);
            if (esock >= 0 && esock_gen == egen) {
                const uint8_t *p; size_t n = dcne_q_peek(&eq, &p);
                if (n) {
                    k = send(esock, p, n, MSG_DONTWAIT);
                    if (k > 0) { dcne_q_took(&eq, (size_t)k); ecnt.to_ap += (uint32_t)k; }
                    else full = errno == EAGAIN || errno == EWOULDBLOCK;       /* else broken: the reading side sees it */
                }
            }
            xSemaphoreGive(slk);
            if (full) vTaskDelay(1);
            else if (k <= 0) break;
        }
    }
}

static bool call_stop(void) { return hang; }
static bool eth_stop(void) { return want || egen != my_gen; }
/* the connection ends (or did not come). failed: say why once in a row, and wait before the next try */
static void eth_end(const char *why, bool failed) {
    bool tell = why != NULL;
    xSemaphoreTake(elk, portMAX_DELAY);
    xSemaphoreTake(slk, portMAX_DELAY);
    if (esock >= 0) { close(esock); esock = -1; }
    if (egen == my_gen) {
        dcne_q_reset(&eq); est = E_IDLE; ebye = false;
        if (failed) { efails++; efail_ms = now32(); if (efails > 1) tell = false; } else efails = 0;
    }
    xSemaphoreGive(slk);
    xSemaphoreGive(elk);
    if (failed) { ecnt.failed++; strlcpy(err, why, sizeof err); ap_ip = 0; }
    if (tell) say("DCNet: %s", why);
}
static void eth_to_dc(int iface, const uint8_t *f, size_t n) {
    xSemaphoreTake(elk, portMAX_DELAY);
    bool got = dcne_to_dc(&es, f, n), ok = egen == my_gen && dcnet_eth_on(iface);
    uint32_t a = es.lease;
    xSemaphoreGive(elk);
    if (!ok || !eout[iface]) return;
    if (got) say("DCNet: the Dreamcast got %u.%u.%u.%u (%s)", (unsigned)(a >> 24), (unsigned)(a >> 16 & 255), (unsigned)(a >> 8 & 255), (unsigned)(a & 255), way(iface));
    /* no room towards the Dreamcast: the access point waits (TCP) rather than losing the frame, but not long */
    for (int t = 0; !eout[iface](f, n); t++) {
        if (t == 5 || eth_stop()) { ecnt.drop_dc++; return; }
        vTaskDelay(1);
    }
    ecnt.to_dc += (uint32_t)n;
}
static void run_eth(uint8_t *in, size_t cap) {
    xSemaphoreTake(elk, portMAX_DELAY);
    bool go = est == E_WANT && !active;
    my_gen = egen;
    int iface = es.iface;
    xSemaphoreGive(elk);
    if (!go) return;
    bool tell = !efails;                                        /* the tries after a failed one are quiet until one works */
    if (tell) say("DCNet: connecting (%s)", way(iface));
    uint32_t ip = find_ap(true);
    if (!ip) { eth_end("no access point found (no internet?)", true); return; }
    int s = eth_stop() ? -1 : connect_to(ip, DCNE_PORT, eth_stop);
    uint8_t h[8];
    if (s >= 0 && send(s, h, dcne_hello(h), 0) != 8) { close(s); s = -1; }
    if (s < 0) { if (eth_stop()) eth_end(NULL, false); else eth_end("could not connect to the access point", true); return; }
    {   /* a quiet game: a connection that died on the way shows within ~2 minutes */
        int one = 1, idle = 60, gap = 15, k = 4;
        setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
        setsockopt(s, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
        setsockopt(s, IPPROTO_TCP, TCP_KEEPINTVL, &gap, sizeof gap);
        setsockopt(s, IPPROTO_TCP, TCP_KEEPCNT, &k, sizeof k);
    }
    erd.have = 0;
    xSemaphoreTake(elk, portMAX_DELAY);
    xSemaphoreTake(slk, portMAX_DELAY);
    esock = s; esock_gen = my_gen;
    if (egen == my_gen) est = E_OPEN;
    xSemaphoreGive(slk);
    xSemaphoreGive(elk);
    ecnt.connected++;
    if (tell) say("DCNet: connected to %s port %u (%s)", ap_name, (unsigned)DCNE_PORT, way(iface));
    xTaskNotifyGive(tx_h);                                      /* what waited meanwhile */
    for (;;) {
        if (want) { eth_end("the Dreamcast makes a call, the Ethernet connection ends", false); return; }
        if (egen != my_gen) { eth_end("the connection ends, another program runs", false); return; }
        if (ebye && !dcne_q_used(&eq)) { eth_end("the program ended", false); return; }
        if (now32() - edc_ms > ETH_QUIET) { eth_end("nothing from the Dreamcast for 5 minutes, the connection ends", false); return; }
        fd_set rs; FD_ZERO(&rs); FD_SET(s, &rs);
        struct timeval tv = { .tv_sec = 0, .tv_usec = 100000 };
        int r = select(s + 1, &rs, NULL, NULL, &tv);
        if (r == 0) continue;
        int k = r < 0 ? -1 : recv(s, in, cap, MSG_DONTWAIT);
        if (k < 0 && r > 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (k <= 0) { eth_end(k == 0 ? "the access point ended the connection" : "the connection to the access point broke", true); return; }
        if (efails) say("DCNet: connected again to %s (%s)", ap_name, way(iface));
        efails = 0; err[0] = 0;                                 /* it answers: only now it counts as working */
        const uint8_t *p = in; size_t n = (size_t)k; int len;
        while ((len = dcne_read(&erd, &p, &n)) > 0) eth_to_dc(iface, erd.buf + 2, (size_t)len);
        if (len < 0) { eth_end("damaged data from the access point", true); return; }
    }
}

static void task(void *arg) {
    (void)arg;
    static uint8_t in[1460], fixed[1025];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (!want) { if (est == E_WANT) run_eth(in, sizeof in); if (!want) continue; }
        want = false;
        uint16_t port = dcnet_port_for(number);
        uint32_t ip = find_ap(false);
        if (!ip) { cnt.failed++; strlcpy(err, "no access point found (no internet?)", sizeof err); end_call("no access point found (no internet?)"); continue; }
        int s = connect_to(ip, port, call_stop);
        if (s < 0) {
            if (!hang) { cnt.failed++; strlcpy(err, "could not connect to the access point", sizeof err); }
            end_call(hang ? "the call ended before DCNet answered" : "could not connect to the access point");
            continue;
        }
        err[0] = 0;
        xSemaphoreTake(lk, portMAX_DELAY);
        if (!active || hang) { xSemaphoreGive(lk); close(s); end_call("the call ended before DCNet answered"); continue; }
        sock = s;
        if (early_n) { send(s, early, early_n, 0); cnt.to_ap += (uint32_t)early_n; early_n = 0; }
        xSemaphoreGive(lk);
        cnt.connected++;
        say("DCNet: connected to %s port %u", ap_name, (unsigned)port);
        tilde = false;
        for (;;) {
            if (hang) { end_call("the Dreamcast hung up"); break; }
            fd_set rs; FD_ZERO(&rs); FD_SET(s, &rs);
            struct timeval tv = { .tv_sec = 0, .tv_usec = 100000 };
            int r = select(s + 1, &rs, NULL, NULL, &tv);
            if (r < 0) { end_call("connection error"); break; }
            if (r == 0) continue;
            int k = recv(s, in, 512, 0);                 /* `fixed` holds twice that */
            if (k <= 0) { end_call("the access point ended the call"); break; }
            size_t m = dcnet_fix_to_dc(&tilde, in, (size_t)k, fixed);
            cnt.to_dc += (uint32_t)m;
            if (out_fn) out_fn(fixed, m);
        }
    }
}

bool dcnet_call(const char *num, dcnet_out_t out, dcnet_done_t done) {
    xSemaphoreTake(lk, portMAX_DELAY);
    if (active) { xSemaphoreGive(lk); return false; }
    strlcpy(number, num, sizeof number);
    out_fn = out; done_fn = done;
    early_n = 0; hang = false; active = true; want = true;
    cnt.calls++;
    xSemaphoreTake(elk, portMAX_DELAY);                   /* its Ethernet programs are over */
    if (es.route == DCNE_R_DCNET) { eth_drop(); es.route = DCNE_R_NONE; dcne__forget(&es); }
    xSemaphoreGive(elk);
    xSemaphoreGive(lk);
    say("DCNet: calling (number %s)", num[0] ? num : "-");
    xTaskNotifyGive(task_h);
    return true;
}

void dcnet_from_dc(const uint8_t *p, size_t n) {
    xSemaphoreTake(lk, portMAX_DELAY);
    if (active) {
        if (sock >= 0) { int k = send(sock, p, n, 0); if (k > 0) cnt.to_ap += (uint32_t)k; }
        else { size_t c = n < sizeof early - early_n ? n : sizeof early - early_n; memcpy(early + early_n, p, c); early_n += c; }
    }
    xSemaphoreGive(lk);
}

void dcnet_hangup(void) { if (active) hang = true; }

size_t dcnet_info_json(char *o, size_t cap) {
    static const char *const m[] = { "off", "prefix", "always" };
    int on = es.route == DCNE_R_DCNET && (es.iface == 2 ? wired_dc_active() : dc_eth_is_active()) ? es.iface : 0;   /* 1 the W5500, 2 the Broadband Adapter */
    uint32_t a = on ? es.lease : 0;
    char ip[16] = "";
    if (a) snprintf(ip, sizeof ip, "%u.%u.%u.%u", (unsigned)(a >> 24), (unsigned)(a >> 16 & 255), (unsigned)(a >> 8 & 255), (unsigned)(a & 255));
    return (size_t)snprintf(o, cap, "{\"selected\":\"%s\",\"star69\":%s,\"mode\":\"%s\",\"active\":%s,\"ap\":\"%s\",\"calls\":%lu,\"connected\":%lu,\"failed\":%lu,\"to_ap\":%lu,\"to_dc\":%lu,"
        "\"eth\":%d,\"eth_up\":%s,\"eth_ip\":\"%s\",\"eth_connected\":%lu,\"eth_failed\":%lu,\"eth_to_ap\":%lu,\"eth_to_dc\":%lu,\"eth_dropped\":%lu,\"fixed\":%s,\"err\":\"%s\"}",
        dcnet_selected() ? "dcnet" : "dcnow", star69 ? "true" : "false", m[dcnet_mode()], active ? "true" : "false", ap_name, (unsigned long)cnt.calls, (unsigned long)cnt.connected,
        (unsigned long)cnt.failed, (unsigned long)cnt.to_ap, (unsigned long)cnt.to_dc,
        on, est == E_OPEN ? "true" : "false", ip, (unsigned long)ecnt.connected, (unsigned long)ecnt.failed, (unsigned long)ecnt.to_ap, (unsigned long)ecnt.to_dc,
        (unsigned long)(ecnt.drop_ap + ecnt.drop_dc), efixed && (dc_eth_is_active() || wired_dc_active()) ? "true" : "false", dcnet_selected() ? err : "");
}

void dcnet_start(void) {
    lk = xSemaphoreCreateMutex();
    slk = xSemaphoreCreateMutex();
    nvs_handle_t h; uint8_t v = DCNET_PREFIX, pre = 255;
    if (nvs_open("dcl", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "dcnet", &v); nvs_get_u8(h, "dcnet_pre", &pre); nvs_close(h); }
    if (v <= DCNET_ALWAYS) mode = v == DCNET_PREFIX ? DCNET_OFF : v;   /* the old *69 setting: plain DCNow! now */
    (void)pre;
    star69 = false;
    /* internal stack: it opens TCP connections (lwIP asserts in tcp_isn otherwise) */
    xTaskCreate(task, "dcnet", 4096, NULL, 6, &task_h);
    task_ext(eth_tx_task, "dcnet_tx", 4096, NULL, 6, &tx_h);
    elk = xSemaphoreCreateMutex();                        /* last: Ethernet frames may be here already */
}
