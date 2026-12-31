/*
 * Internet for the Dreamcast over the serial cable (E-3).
 *
 * The cable passes the Dreamcast's serial bytes in channel SER. They first meet a Hayes modem
 * stub (hayes_model.h): AT -> OK, ATD -> CONNECT. After CONNECT the bytes are PPP. They go
 * through the frame filter (hdlc_model.h: TTL 64, PowerSmash double SYN) into lwIP's PPP server.
 * Without its home address the Dreamcast gets 192.168.98.2, we are 192.168.98.1 (also its DNS: dnsd.c; the Dreamcast network, ipplan_model.h). lwIP's NAPT
 * (outgoing side = the Wi-Fi) is switched on for the PPP interface, as iptables MASQUERADE
 * is on a DreamPi. The call ends when the Dreamcast closes PPP, or when "AT" shows up again.
 *
 * Locking: `lk` guards the call state. The lwIP callbacks (output, status) never take it:
 * they run on lwIP's thread while we may be waiting for that thread under the lock.
 */
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"
#include "lwip/pbuf.h"
#include "sdkconfig.h"
#include "lwip/ip4_addr.h"
#include "lwip/lwip_napt.h"
#include "netif/ppp/ppp_impl.h"
#include "netif/ppp/pppapi.h"
#include "netif/ppp/pppos.h"
#include "link_model.h"
#include "hayes_model.h"
#include "pppout_model.h"

#include "dcnet_model.h"
#include "hdlc_model.h"
#include "callend_model.h"
#include "serq_model.h"
#include "ipplan_model.h"
#include "app.h"

/* The serial line takes the simple path of the UART/USB builds (a packet goes out only if the link has
   room, no packet queues, no pacing). Tried first on the branch test/serial-no-queue: with it, Quake III's
   master list loads over serial and the game plays (Dec 2026). The SPI link's serial queue
   (serq_model.h, UDP before TCP) stays in the code: set to 0 to bring it back (docs/STATUS.md, to do). */
#define DCL_NO_SERQ 1
#define DCL_SERQ (CONFIG_DCL_LINK_SPI && !DCL_NO_SERQ)

/* a call or a Dreamcast network session is going on (was in dcapi.c, removed 2026-12-11) */
bool dc_session_busy(void) { return dcnet_active() || ppp_srv_up() || dc_eth_is_active() || wired_dc_active(); }

static const char *TAG = "ppp";


enum { ST_CMD, ST_PPP, ST_DCNET };
enum { C_UP, C_DOWN, C_DCNET_DONE };
typedef struct { uint8_t what; uint32_t session; int err; } ctl_t;

static SemaphoreHandle_t lk;
static QueueHandle_t ctl_q;
static hayes_t hay;
static hdlc_t flt;
static hdlc_t *dcw;                         /* DCNet: only watches for the Dreamcast talking AT again (during the call) */
static void dcw_drop(void *ctx, const uint8_t *p, size_t n) { (void)ctx; (void)p; (void)n; }
static ppp_pcb *pcb;
static struct netif pppif;
static uint32_t session;                    /* bumped for every call; late events of an old call are ignored */
static int st = ST_CMD;
static int carrier;                         /* who carries the call: 0 = the serial cable, 1 = the USB modem */
static volatile bool up;
static bool enabled = true;
static struct { uint32_t sessions, dials, stray, lwip_drop, q_drop; } cnt;
uint32_t ppp_queue_drops(void) { return cnt.q_drop; }   /* burst.c: drops in the box on the serial way */

#define say say_line

/* bytes to the Dreamcast; waits a little when the link queue is full */
static size_t ser_out(const void *data, size_t len) {
    const uint8_t *d = data; size_t done = 0;
    if (carrier == 1) return usbmodem_write(data, len);
    tracelog_serial(false, false, d, len);
    while (done < len) {
        size_t c = len - done; if (c > SERQ_PIECE) c = SERQ_PIECE;   /* the cable holds ~20 ms + two pieces: small pieces keep that short */
        int tries = 0;
        while (!link_send(LINK_CH_SER, d + done, c)) {     /* rare: packets reach here only with room (serq_feed_ok / serq_admit) */
            if (++tries > 50) return done;
            link_wait_room(20);
        }
        link_note_ser_out(c);
        done += c;
    }
    return done;
}

/* DCNet's bytes (dcnet.c's task, which may wait): no faster than the line carries them (serq_model.h) */
static size_t dcnet_ser_out(const void *data, size_t len) {
    static serq_pace_t pc;
    const uint8_t *d = data;
    for (size_t done = 0; done < len; ) {
        size_t c = len - done < SERQ_STREAM_PIECE ? len - done : SERQ_STREAM_PIECE;
        uint32_t wait;
        while (!serq_pace_ok(&pc, (uint64_t)esp_timer_get_time(), serq_stream_baud((float)link_wire_baud()), &wait)) vTaskDelay(serq_ticks(wait));
        size_t m = ser_out(d + done, c);
        serq_pace_sent(&pc, (uint32_t)m);
        done += m;
        if (m != c) return done;
    }
    leds_dc_data++;
    return len;
}

static void sq_clear(void);                  /* the serial queue (below) */
static volatile bool call_lan;               /* this call: the Dreamcast has its home address, no NAT (dclan.c) */

static void sq_sent(size_t n);                 /* the serial queue's pacing (below) */
/* lwIP's frames to the Dreamcast, with the header raw (7E FF 03) as DreamPi's patched ppp_async
   sends it: lwIP escapes the 03 (7D 23) while the default ACCM holds, during LCP (pppout_model.h).
   Runs in lwIP's thread only. */
static pppout_t ppo;
static u32_t out_cb(ppp_pcb *p, const void *data, u32_t len, void *ctx) {
    (void)p; (void)ctx;
    static uint8_t b[256 + 2];
    const uint8_t *d = data;
    if (carrier == 0) sq_sent(len);
    for (u32_t done = 0; done < len; ) {
        size_t c = len - done < 256 ? len - done : 256;
        size_t m = pppout_run(&ppo, d + done, c, b);
        if (m && ser_out(b, m) != m) return done;
        done += (u32_t)c;
    }
    return len;
}

/* PAP as DreamPi asks for it (its peers file has "auth", its pap-secrets `* * "" *`): every call
   is asked for a login and any user name and password is taken. Alien Front Online waits at
   "Verifying user name and password..." for this and never went on without it (2026-12-09); its
   user name is the game's account name. lwIP's server only knows one fixed login, so its check
   is replaced at link time (CMakeLists.txt: --wrap=auth_check_passwd). A Dreamcast that refuses to
   log in gets the next call without it. */
static char login_user[33];
static volatile bool login_seen;
static bool no_auth_next;
int __wrap_auth_check_passwd(ppp_pcb *p, char *auser, unsigned int userlen, char *apasswd, unsigned int passwdlen, const char **msg, int *msglen);
int __wrap_auth_check_passwd(ppp_pcb *p, char *auser, unsigned int userlen, char *apasswd, unsigned int passwdlen, const char **msg, int *msglen) {
    (void)p; (void)apasswd; (void)passwdlen;
    size_t k = userlen < sizeof login_user - 1 ? userlen : sizeof login_user - 1;
    for (size_t i = 0; i < k; i++) login_user[i] = (auser[i] >= 32 && auser[i] < 127) ? auser[i] : '?';
    login_user[k] = 0;
    login_seen = true;
    *msg = "Login ok";
    *msglen = 8;
    return 1;
}

/* Alien Front Online (and a few others) will not dial a number shorter than 7 digits (Dreamcast Live) */
void dial_note(const char *number) {
    size_t d = 0;
    for (const char *c = number; c && *c; c++) if (*c >= '0' && *c <= '9') d++;
    if (number && *number && d < 7) say("note: %s is a short number; Alien Front Online needs a 7-digit one such as 111-1111 in the Dreamcast's settings", number);
}

/* what the Dreamcast's ISP settings sent in this call (games read different copies of them:
   comparing a game that works with one that does not shows the difference) */
static void ip4s(char *o, size_t cap, bool has, const uint8_t *a) {
    if (!has) snprintf(o, cap, "not asked");
    else if (!(a[0] | a[1] | a[2] | a[3])) snprintf(o, cap, "automatic");
    else snprintf(o, cap, "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
}
static void settings_line(void) {
    const pppcfg_t *c = &flt.cfg;
    char a[20], d1[20], d2[20], lg[48];
    ip4s(a, sizeof a, c->has_addr, c->addr); ip4s(d1, sizeof d1, c->has_dns1, c->dns1); ip4s(d2, sizeof d2, c->has_dns2, c->dns2);
    if (login_seen) snprintf(lg, sizeof lg, "login \"%.24s\"", login_user); else snprintf(lg, sizeof lg, "no login");
    say("PPP: the Dreamcast's settings: %s%s, address %s, DNS %s / %s%s (all taken, as on DreamPi)", lg,
        c->auth == 0xC223 ? " (asked for CHAP)" : "", a, d1, d2,
        (c->has_dns1 && (c->dns1[0] | c->dns1[1] | c->dns1[2] | c->dns1[3]) && dnsd_redirect_on()) ? "; its saved DNS is answered here too" : "");
}

static void status_cb(ppp_pcb *p, int err, void *ctx) {
    (void)p;
    ctl_t c = { .what = err == PPPERR_NONE ? C_UP : C_DOWN, .session = (uint32_t)(uintptr_t)ctx, .err = err };
    if (err == PPPERR_NONE && !call_lan) { ip_napt_enable_no(pppif.num, 1); dcside_heard(&pppif); }   /* no home address for the Dreamcast: NAT as before */
    xQueueSend(ctl_q, &c, 0);
}

static void emit_to_lwip(void *ctx, const uint8_t *p, size_t n) {
    (void)ctx;
    if (pcb && pppos_input_tcpip(pcb, p, (int)n) != ERR_OK) cnt.lwip_drop++;
}

/* end the call (lk held): close, wait until lwIP lets go of it, free */
static void teardown_locked(void) {
    if (!pcb) return;
    sq_clear();                                    /* nothing queued may reach a PPP that is going away */
    pppapi_close(pcb, 1);
    bool freed = false;
    for (int i = 0; i < 80 && !freed; i++) {
        if (pppapi_free(pcb) == ERR_OK) freed = true; else vTaskDelay(pdMS_TO_TICKS(25));
    }
    if (!freed) { ESP_LOGW(TAG, "call still closing (LCP); freed when lwIP reports it down"); return; }   /* normal after a lost carrier: the C_DOWN path frees it */
    pcb = NULL;
    session++;
    dnsd_set_listen(0, false, 0);                     /* also a call that never came up: it listened from the start */
    if (up) { up = false; dcnow_set_online(0, false); }
    st = ST_CMD;
    carrier = 0;
}

/* packets to the Dreamcast pass the DreamPi helper rules (dc2k2, dcvoip: ipfilter_model.h) */
static ipf_t ipf_in;
static netif_output_fn ppp_output_orig;
static err_t ppp_output_to_dc(struct netif *nif, struct pbuf *p, const ip4_addr_t *dst);

/* ---- the serial line's queue (serq_model.h): whole packets wait here, UDP before TCP, and
   the cable gets one at a time. Only touched in lwIP's context (its thread or the core lock). */
#if DCL_SERQ
static serq_t sq;
static serq_pace_t pace;                       /* what waits on the cable for the line (estimate) */
static volatile bool feed_posted;
static esp_timer_handle_t feed_timer;
static void sq_drop(void *p) { pbuf_free((struct pbuf *)p); }
static void sq_feed_cb(void *a);
static void feed_timer_cb(void *a) {           /* esp_timer task: go on in lwIP's thread */
    (void)a;
    if (!feed_posted) { feed_posted = true; if (tcpip_try_callback(sq_feed_cb, NULL) != ERR_OK) feed_posted = false; }
}
static void sq_feed(void) {
    struct pbuf *q;
    float wire = (float)link_wire_baud();
    while (!serq_empty(&sq)) {
        uint32_t wait = 0;
        if (!serq_feed_ok((uint32_t)link_backlog())) return;          /* the link task wakes us (ppp_serial_room) */
        if (!serq_pace_ok(&pace, (uint64_t)esp_timer_get_time(), wire, &wait)) {
            if (!feed_timer) {
                esp_timer_create_args_t a = { .callback = feed_timer_cb, .name = "serq" };
                if (esp_timer_create(&a, &feed_timer) != ESP_OK) return;
            }
            esp_timer_stop(feed_timer);
            esp_timer_start_once(feed_timer, wait);
            return;
        }
        q = serq_next(&sq, NULL);
        if (netif_is_up(&pppif)) ppp_output_orig(&pppif, q, NULL);   /* ser_out counts its bytes into pace */
        pbuf_free(q);
    }
}
static void sq_feed_cb(void *a) { (void)a; feed_posted = false; sq_feed(); }
static void sq_sent(size_t n) { serq_pace_now(&pace, (uint64_t)esp_timer_get_time(), (float)link_wire_baud()); serq_pace_sent(&pace, (uint32_t)n); }
/* the link task: the cable took bytes; go on in lwIP's thread if something waits */
void ppp_serial_room(void) {
    if (feed_posted || serq_empty(&sq) || !serq_feed_ok((uint32_t)link_backlog())) return;
    feed_posted = true;
    if (tcpip_try_callback(sq_feed_cb, NULL) != ERR_OK) feed_posted = false;
}
static void sq_clear(void) { LOCK_TCPIP_CORE(); serq_clear(&sq, sq_drop); pace.q = 0; UNLOCK_TCPIP_CORE(); }
#else
void ppp_serial_room(void) {}
static void sq_clear(void) {}
static void sq_sent(size_t n) { (void)n; }
#endif

static err_t ppp_output_to_dc(struct netif *nif, struct pbuf *p, const ip4_addr_t *dst) {
    if (!pcb || !netif_is_up(nif)) return ERR_IF;              /* the call ended (lwIP's thread: pppapi_free runs here too) */
    leds_dc_data++;
    ipf_in.public_ip = pubip_get(); ipf_in.dnat = dnat_rules();
    if (carrier != 0) {                                        /* the USB modem has its own buffer */
        if (p->len == p->tot_len && !ipf_to_dc(&ipf_in, (uint8_t *)p->payload, p->len)) return ERR_OK;
        return ppp_output_orig(nif, p, dst);
    }
#if DCL_SERQ
    struct pbuf *c = pbuf_clone(PBUF_RAW, PBUF_RAM, p);       /* own copy: a Wi-Fi buffer must not wait here */
    if (!c) { cnt.q_drop++; return ERR_OK; }
    if (!ipf_to_dc(&ipf_in, (uint8_t *)c->payload, c->len)) { pbuf_free(c); return ERR_OK; }   /* an older session's TCP */
    uint32_t d0 = sq.dropped;
    serq_put(&sq, c, c->tot_len, serq_is_fast(c->payload, c->len), sq_drop);
    cnt.q_drop += sq.dropped - d0;
    sq_feed();
    return ERR_OK;
#else
    if (!serq_admit((uint32_t)link_room(), p->tot_len)) { cnt.q_drop++; return ERR_OK; }   /* full: drop, never wait in lwIP's thread */
    if (p->len == p->tot_len && !ipf_to_dc(&ipf_in, (uint8_t *)p->payload, p->len)) return ERR_OK;
    return ppp_output_orig(nif, p, dst);
#endif
}

/* DCNet ended (dcnet.c's task): back to the modem's command mode, tell the Dreamcast */
static void dcnet_done(void) { ctl_t c = { .what = C_DCNET_DONE, .session = session }; xQueueSend(ctl_q, &c, 0); }

static uint32_t dc_addr, our_addr;           /* this call's addresses (network order) */
uint32_t ppp_dc_ip(void) { return up ? dc_addr : 0; }
struct netif *ppp_dc_netif(void) { return &pppif; }
bool ppp_dc_lanmode(void) { return call_lan; }
/* the page's experiments for serial and modem calls (off by default; saved; from the next call on):
   mss: TCP's MSS clamped to 536 in SYNs both ways (a game packet waits ~50 ms instead of ~130 ms
        behind a TCP segment at 115200); a game that expects a message of over 536 bytes in one
        read() may break
   vj:  Van Jacobson TCP header compression towards the Dreamcast, when it asks (DreamPi runs pppd
        with novj) */
static volatile bool exp_mss, exp_vj;
#if VJ_SUPPORT
#define VJ_BUILT 1
#else
#define VJ_BUILT 0
#endif
static void exp_save(const char *k, bool on) {
    nvs_handle_t h;
    if (nvs_open("dcl", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, k, on); nvs_commit(h); nvs_close(h); }
}
bool ppp_exp_mss(void) { return exp_mss; }
bool ppp_exp_vj(void) { return exp_vj; }
void ppp_set_exp(bool mss, bool vj) {
    if (mss != exp_mss) { exp_mss = mss; exp_save("ppp_mss", mss); say(mss ? "PPP: TCP packets to and from the Dreamcast at most 536 bytes (from the next call)" : "PPP: TCP packet size as the two ends agree (from the next call)"); }
    if (vj != exp_vj) {
#if VJ_SUPPORT
        exp_vj = vj; exp_save("ppp_vj", vj); say(vj ? "PPP: TCP header compression (VJ) towards the Dreamcast when it asks (from the next call)" : "PPP: no TCP header compression, as DreamPi (from the next call)");
#else
        say("PPP: this build has no VJ header compression");
#endif
    }
}
static bool fast_echo;                      /* Capcom matching: LCP echo every second, 4 missed = gone (netlink.py capcom) */

static bool start_ppp(int who) {
    teardown_locked();
    if (pcb) { say("PPP: the last call has not ended yet; restart the box if this repeats"); return false; }
    carrier = who;
    sq_clear();
    memset(&pppif, 0, sizeof pppif);
    hdlc_init(&flt, emit_to_lwip, NULL);
    pppout_init(&ppo);
    flt.ipf.mss_max = ipf_in.mss_max = exp_mss ? 536 : 0;
    flt.ipf.tcp_ports = ipf_in.tcp_ports = dcside_ports();
    dcside_new_session();                    /* a call: the last program's TCP answers are not for this one */
    pcb = pppapi_pppos_create(&pppif, out_cb, status_cb, (void *)(uintptr_t)session);
    if (!pcb) { say("PPP: out of memory"); carrier = 0; return false; }
#if VJ_SUPPORT
    /* one way only: we compress what goes TO the Dreamcast when it asks for it (the downloads; our
       to-Dreamcast rules run before lwIP compresses), but never ask it to compress what it sends:
       its compressed packets would slip past the from-Dreamcast rules (TTL, address swaps,
       which also change TCP checksums a compressed packet carries unchanged) */
    pcb->ipcp_wantoptions.neg_vj = 0;
    pcb->ipcp_allowoptions.neg_vj = exp_vj;                     /* off: as DreamPi's novj */
#endif
    ppp_output_orig = pppif.output;
    pppif.output = ppp_output_to_dc;
    ip4_addr_t our, his;
    ip4_addr_set_u32(&our, lwip_htonl(IPP_BOX));         /* the Dreamcast network (ipplan_model.h); the home address replaces these in dclan.c */
    ip4_addr_set_u32(&his, lwip_htonl(IPP_PPP_DC));
    /* as DreamPi's autoconfigure_ppp: the VPN's tun+1/tun+2, else the home network's .98/.99 */
    uint32_t vip = vpn_dc_addr(), lthis, ldc;
    call_lan = dclan_addrs(&lthis, &ldc);
    if (vip) { his.addr = lwip_htonl(vip); our.addr = lwip_htonl(vip + 1); }
    else if (call_lan) { his.addr = lwip_htonl(ldc); our.addr = lwip_htonl(lthis); }
    dc_addr = his.addr; our_addr = our.addr;
    /* the DNS answers from the start of the call, not only once the box has heard "up": a game can
       ask within a few ms of the addresses being agreed (Alien Front Online: 13 ms), before the DNS
       task's socket existed, and lwIP's "port unreachable" made it hang (field log 2026-12-09) */
    dnsd_set_listen(0, true, lwip_ntohl(our_addr));
    flt.ipf.dnr = ipf_in.dnr = dnsd_redirect_table();
    flt.ipf.dns_box = ipf_in.dns_box = lwip_ntohl(our_addr);
    ppp_set_ipcp_ouraddr(pcb, &our);
    ppp_set_ipcp_hisaddr(pcb, &his);
    ppp_set_ipcp_dnsaddr(pcb, 0, &our);
    /* the Dreamcast speaks first (as with DreamPi, whose pppd starts after CONNECT): our first LCP
       request went out with "CONNECT" itself, the Dreamcast was not listening yet, and lwIP asked
       again only after 6 s, so every call took ~6 s to come up (field logs 0.5.0.2-0.5.0.5). Silent:
       we answer the Dreamcast's request with ours. Retries after 3 s, as pppd. */
    ppp_set_silent(pcb, 1);
    pcb->settings.fsm_timeout_time = 3;
    if (fast_echo) { pcb->settings.lcp_echo_interval = 1; pcb->settings.lcp_echo_fails = 4; fast_echo = false; }
    login_seen = false;
    if (!no_auth_next) { ppp_set_auth(pcb, PPPAUTHTYPE_PAP, "dream", "cast"); ppp_set_auth_required(pcb, 1); }
    no_auth_next = false;
    if (pppapi_listen(pcb) != ERR_OK) {
        say("PPP: could not start the server");
        pppapi_free(pcb); pcb = NULL;
        carrier = 0;
        return false;
    }
    st = ST_PPP;
    cnt.sessions++;
    return true;
}

void ser_from_dc(const uint8_t *p, size_t n) {
    tracelog_serial(false, true, p, n);
    xSemaphoreTake(lk, portMAX_DELAY);
    if (!enabled || carrier == 1) {             /* off, or a USB modem call is up: only the monitor */
        ser_mon_add(true, p, n);
        xSemaphoreGive(lk);
        return;
    }
    size_t i = 0;
    while (i < n) {
        if (st == ST_CMD) {
            char o[160]; size_t ol;
            hay.baud = link_port_baud();       /* CONNECT <port speed>, as DreamPi on the serial cable */
            hayes_ev_t ev = hayes_byte(&hay, p[i], o, sizeof o, &ol);
            ser_mon_add(true, &p[i], 1);
            if (ol) { ser_out(o, ol); ser_mon_add(false, (const uint8_t *)o, ol); }
            char num[32];
            if (ev == HAYES_DIAL && dcnet_wanted(dcnet_mode(), hay.number, false, num, sizeof num)) {
                cnt.dials++;
                say("Dreamcast dialled %s; passing the call to DCNet", hay.number);
                teardown_locked();
                if (dcnet_call(num, dcnet_ser_out, dcnet_done)) { st = ST_DCNET; carrier = 0; if (!dcw) dcw = malloc(sizeof *dcw); if (dcw) hdlc_init(dcw, dcw_drop, NULL); }
                else { size_t k = hayes_no_carrier(&hay, o, sizeof o); ser_out(o, k); }
                i++;
            } else if (ev == HAYES_DIAL) {
                cnt.dials++;
                say("Dreamcast dialled%s%s; starting PPP", hay.number[0] ? " " : "", hay.number);
                dial_note(hay.number);
                if (!start_ppp(0)) {
                    size_t k = hayes_no_carrier(&hay, o, sizeof o);
                    ser_out(o, k);
                }
                i++;
            } else if (ev == HAYES_PPP_FLAG) {
                say("PPP started without a dial");
                if (!start_ppp(0)) i++;          /* on success the same byte goes again, now as PPP */
            } else {
                i++;
            }
        } else if (st == ST_DCNET) {                 /* the bytes go to DCNet as they are */
            dcnet_from_dc(p + i, n - i);
            if (dcw) hdlc_feed(dcw, p + i, n - i, (uint32_t)(esp_timer_get_time() / 1000));
            i = n;
            if (dcw && dcw->saw_at) { dcw->saw_at = false; say("Dreamcast sent AT during the DCNet call; ending it"); dcnet_hangup(); }
        } else {
            flt.ipf.public_ip = pubip_get(); flt.ipf.dnat = dnat_rules();
            hdlc_feed(&flt, &p[i], 1, (uint32_t)(esp_timer_get_time() / 1000));
            i++;
            if (flt.saw_at) {                   /* the Dreamcast is at its modem again: the call is over */
                cnt.stray++;
                say("Dreamcast sent AT during PPP; ending the call");
                teardown_locked();
                hayes_init(&hay);
                char o[160]; size_t ol;
                hayes_byte(&hay, 'A', o, sizeof o, &ol);
                hayes_byte(&hay, 'T', o, sizeof o, &ol);
                if (ol) ser_out(o, ol);
            }
        }
    }
    xSemaphoreGive(lk);
}

/* ---- a call that came in through the USB modem (usbmodem.c) ---- */
bool ppp_modem_call_start(bool capcom) {
    xSemaphoreTake(lk, portMAX_DELAY);
    fast_echo = capcom;
    bool ok = enabled && start_ppp(1);
    xSemaphoreGive(lk);
    return ok;
}

void ppp_modem_bytes(const uint8_t *p, size_t n) {
    xSemaphoreTake(lk, portMAX_DELAY);
    if (carrier == 1 && pcb && st == ST_PPP) {
        flt.ipf.public_ip = pubip_get(); flt.ipf.dnat = dnat_rules();
        hdlc_feed(&flt, p, n, (uint32_t)(esp_timer_get_time() / 1000));
    }
    xSemaphoreGive(lk);
}

void ppp_modem_call_end(void) {
    xSemaphoreTake(lk, portMAX_DELAY);
    if (carrier == 1) teardown_locked();
    xSemaphoreGive(lk);
}

bool ppp_srv_up(void) { return up; }

/* a serial call ends like a modem call when its Dreamcast is gone: off, a W5500/SD program, a
   computer took the serial port, or no cable (callend_model.h). From the link's hello task. */
void ppp_cable_check(void) {
    static ce_t ce;
    xSemaphoreTake(lk, portMAX_DELAY);
    bool call = carrier == 0 && (st == ST_DCNET || (st == ST_PPP && pcb));
    int why = ce_step(&ce, call, link_cable_mode(), link_ser_here(), link_is_up(), (uint32_t)(esp_timer_get_time() / 1000));
    if (why) {
        say("serial call over: %s", ce_why_text[why]);
        if (st == ST_DCNET) dcnet_hangup();          /* dcnet_done puts the modem back in command mode */
        else {
            teardown_locked();
            hayes_init(&hay);
            char o[32]; size_t k = hayes_no_carrier(&hay, o, sizeof o);
            if (k) ser_out(o, k);
        }
    }
    xSemaphoreGive(lk);
}

void ppp_srv_set_enabled(bool on) {
    xSemaphoreTake(lk, portMAX_DELAY);
    if (!on) { teardown_locked(); if (st == ST_DCNET) { dcnet_hangup(); st = ST_CMD; } hayes_init(&hay); }
    enabled = on;
    xSemaphoreGive(lk);
    say("Internet for the Dreamcast over serial: %s", on ? "on" : "off (serial bytes go to the monitor)");
}

static void ctl_task(void *arg) {
    (void)arg;
    ctl_t c;
    for (;;) {
        if (xQueueReceive(ctl_q, &c, portMAX_DELAY) != pdTRUE) continue;
        if (c.session != session) continue;                       /* an old call */
        if (c.what == C_DCNET_DONE) {
            xSemaphoreTake(lk, portMAX_DELAY);
            if (st == ST_DCNET) {
                st = ST_CMD;
                free(dcw); dcw = NULL;
                hayes_init(&hay);
                char o[32]; size_t k = hayes_no_carrier(&hay, o, sizeof o);
                if (k) ser_out(o, k);
            }
            xSemaphoreGive(lk);
        } else if (c.what == C_UP) {
            up = true;
            uint32_t d = lwip_ntohl(dc_addr), o = lwip_ntohl(our_addr);
            say("PPP is up: Dreamcast %u.%u.%u.%u, DNS and gateway %u.%u.%u.%u%s", (unsigned)(d >> 24), (unsigned)(d >> 16 & 255), (unsigned)(d >> 8 & 255), (unsigned)(d & 255),
                (unsigned)(o >> 24), (unsigned)(o >> 16 & 255), (unsigned)(o >> 8 & 255), (unsigned)(o & 255), vpn_dc_addr() ? " (VPN addresses, as on DreamPi: only the VPN's game networks go through the tunnel, everything else goes out as the home address)" : "");
            dnsd_set_listen(0, true, o);
            flt.ipf.dnr = ipf_in.dnr = dnsd_redirect_table();     /* every DNS question to this box (dnsd.c's switch) */
            flt.ipf.dns_box = ipf_in.dns_box = o;
            dcnow_set_online(0, true);
            settings_line();
        } else {
            static const char *const why[] = { "ended", "bad parameter", "could not open", "no device", "out of memory",
                "closed", "connection lost", "login refused", "protocol failed", "no answer from the Dreamcast",
                "idle", "time limit", "loopback" };
            say("PPP %s", c.err >= 0 && c.err < 13 ? why[c.err] : "ended");
            if (c.err == PPPERR_AUTHFAIL && !login_seen) {
                no_auth_next = true;
                say("PPP: the Dreamcast did not log in (PAP); the next call goes without a login");
            }
            tracelog_session_end();
            xSemaphoreTake(lk, portMAX_DELAY);
            if (c.session == session) {
                bool modem = carrier == 1;
                teardown_locked();
                if (modem) usbmodem_call_over();
                else {
                    char o[32]; size_t k = hayes_no_carrier(&hay, o, sizeof o);
                    if (k) ser_out(o, k);
                }
            }
            xSemaphoreGive(lk);
        }
    }
}

/* the LED: which line a call is on, and whether it is still being set up */
int ppp_led_way(bool *setting_up) {
    bool call = st == ST_DCNET || (st == ST_PPP && pcb);
    if (setting_up) *setting_up = call && st == ST_PPP && !up;
    return call ? (carrier == 1 ? 2 : 1) : 0;
}
uint32_t ppp_frames_in(void) { return flt.frames; }

size_t net_info_json(char *out, size_t cap) {
    uint32_t q, fwd, ovr, nx, ok, fail; int n_ovr, n_up; char last[128];
    dnsd_info(&q, &fwd, &ovr, &nx, &n_ovr, &n_up, last, sizeof last);
    dcnow_info(&ok, &fail);
    char idj[220]; dcnow_id_json(idj, sizeof idj);
    char le[260]; size_t ln = json_escape(le, sizeof le - 1, last, strlen(last)); le[ln] = 0;
    uint32_t rd, ra, fa, fl; dnsd_redirect_counts(&rd, &ra); dcfix_counts(&fa, &fl);
    return (size_t)snprintf(out, cap,
        "{\"on\":%s,\"mode\":\"%s\",\"via\":\"%s\",\"up\":%s,\"calls\":%lu,\"dials\":%lu,\"stray_at\":%lu,"
        "\"frames\":%lu,\"ttl_fixed\":%lu,\"syn_dropped\":%lu,\"fcs_bad\":%lu,\"lwip_drop\":%lu,\"queue_full\":%lu,\"old_tcp_dropped\":%lu,"
        "\"dns\":{\"tcp\":%s,\"queries\":%lu,\"forwarded\":%lu,\"cached\":%lu,\"overridden\":%lu,\"refused\":%lu,\"overrides\":%d,\"servers\":%d,\"last\":\"%s\",\"redirect\":%s,\"redirected\":%lu},\"fixed_arp\":%lu,"
        "\"dcnow\":{\"on\":%s,\"ok\":%lu,\"failed\":%lu,\"id\":%s},\"mss\":%s,\"vj\":%s,\"vj_built\":%s,\"mss_clamped\":%lu}",
        enabled ? "true" : "false", st == ST_PPP ? "ppp" : st == ST_DCNET ? "dcnet" : "command", carrier == 1 ? "USB modem" : "serial cable", up ? "true" : "false",
        (unsigned long)cnt.sessions, (unsigned long)cnt.dials, (unsigned long)cnt.stray,
        (unsigned long)flt.frames, (unsigned long)flt.ipf.ttl_fixed, (unsigned long)flt.ipf.syn_dropped,
        (unsigned long)flt.fcs_bad, (unsigned long)cnt.lwip_drop, (unsigned long)cnt.q_drop, (unsigned long)ipf_in.stray_dropped,
        dnsd_tcp() ? "true" : "false", (unsigned long)q, (unsigned long)fwd, (unsigned long)dnsd_cached(), (unsigned long)ovr, (unsigned long)nx, n_ovr, n_up, le,
        dnsd_redirect_on() ? "true" : "false", (unsigned long)rd, (unsigned long)fa,
        dcnow_enabled() ? "true" : "false", (unsigned long)ok, (unsigned long)fail, idj,
        exp_mss ? "true" : "false", exp_vj ? "true" : "false", VJ_BUILT ? "true" : "false", (unsigned long)(flt.ipf.mss_clamped + ipf_in.mss_clamped));
}

void ppp_srv_start(void) {
    {   nvs_handle_t h; uint8_t a = 0, b = 0;
        if (nvs_open("dcl", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "ppp_mss", &a); nvs_get_u8(h, "ppp_vj", &b); nvs_close(h); }
        exp_mss = a; exp_vj = b && VJ_BUILT; }
    lk = xSemaphoreCreateMutex();
    ctl_q = xQueueCreate(8, sizeof(ctl_t));
    hayes_init(&hay);
    hdlc_init(&flt, emit_to_lwip, NULL);
    task_ext(ctl_task, "ppp_ctl", 4096, NULL, 6, NULL);
    dnsd_start();
    dcnow_start();
    dcnet_start();
}
