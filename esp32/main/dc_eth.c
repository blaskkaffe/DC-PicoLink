/*
 * Internet for the Dreamcast over the cable's W5500 network (E-4).
 *
 * The cable emulates the W5500; its Ethernet frames come in channel ETH (the same frames a
 * Pi sees on USB). Here they are the "wire" of a second network interface, 192.168.98.1/24 (the Dreamcast network, shared with the BBA socket and PPP: ipplan_model.h)
 * (the same address a DreamPi uses on the cable), with a DHCP server (the Dreamcast gets
 * 192.168.98.2-.99), this box as gateway and DNS (dnsd.c), and NAT out through the Wi-Fi.
 * The TTL / PowerSmash rules (ipfilter_model.h) are applied to what the Dreamcast sends.
 * DCNow! reports run while the Dreamcast has sent frames in the last 30 seconds.
 *
 * With DCNet chosen a program that asks for an address gets it from DCNet: its frames go there and back
 * as they are (dcnet.c, dcneteth_model.h), only what is for this box itself comes in here.
 *
 * Difference to the Pi: the Pi hands out the revival DNS server directly; here the DHCP offer
 * names this box, so DCNow! can see which game is looking up its server.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "esp_heap_caps.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "link_model.h"
#include "ipfilter_model.h"
#include "app.h"
#include "dcfix_model.h"
#include "ipplan_model.h"
#include "lwip/netif.h"
#include "dhcpserver/dhcpserver.h"
#include "ethtrace_model.h"
#include "lwip/lwip_napt.h"
#include "lwip/tcpip.h"
#include "lwip/ip4.h"
#include "lwip/priv/tcp_priv.h"

static const char *TAG = "dc_eth";
#define ETH_IP   IPP_BOX               /* 192.168.98.1 (ipplan_model.h) */
#define QUIET_US (30 * 1000000LL)

static esp_netif_t *eth_if;
static ipf_t ipf;                     /* only used from the link's reader task */
static ipf_t ipf_in;                  /* packets to the Dreamcast (lwIP's task): DreamPi helper rules */
static volatile int64_t last_dc_us = -QUIET_US * 2;
static volatile bool active;
static uint32_t lease_ip;              /* the Dreamcast's address: DHCP lease, or learnt from its frames (network order) */
static struct { uint32_t rx, tx, tx_drop, rx_drop, leases, bytes; char last_ip[16]; } cnt;   /* bytes: both ways, for the page's speed */

/* the first frames of each Dreamcast session, both ways, one line each in the log: shows where a
   game stops (no DNS question, an ARP without answer, a SYN without SYN-ACK) */
#define TRACE_N 12
static volatile int trace_in, trace_out;
void dcside_trace_new(void) { trace_in = trace_out = 0; }
void dcside_trace(bool from_dc, const uint8_t *f, size_t n) {
    volatile int *c = from_dc ? &trace_in : &trace_out;
    if (*c >= TRACE_N) return;
    (*c)++;
    char l[120];
    ethtrace_line(f, n, l, sizeof l);
    say_line("Ethernet %s %s", from_dc ? "DC>" : ">DC", l);
}

static esp_err_t tx_cb(void *h, void *buf, size_t len) {
    (void)h;
    if (esp_timer_get_time() - last_dc_us < QUIET_US) dcside_trace(false, buf, len);
    if (!link_is_up() || len > 1514) { cnt.tx_drop++; return ESP_OK; }
    ipf_in.public_ip = pubip_get(); ipf_in.dnat = dnat_rules();
    if (!ipf_ether_to_dc(&ipf_in, buf, len)) return ESP_OK;   /* dc2k2 / dcvoip rules; an older session's TCP (ipfilter_model.h) */
    tracelog_eth(false, false, buf, len);
    /* no waiting here (lwIP's thread: a wait stalled every other path, up to 200 ms): with the
       link full the frame is dropped, as a real W5500 drops what does not fit its receive buffer
       and a network card with a full ring does; TCP sends it again, a game's next UDP packet is
       newer anyway. The link ring (8 KiB) and the cable's W5500 buffer still absorb bursts. */
    if (link_send(LINK_CH_ETH, buf, len)) { cnt.tx++; cnt.bytes += len; leds_dc_data++; return ESP_OK; }
    cnt.tx_drop++;
    return ESP_OK;
}

/* a frame from DCNet (dcnet.c's task); false = no room in the link now, it comes again */
static bool dcnet_out(const uint8_t *f, size_t n) {
    if (!link_is_up()) { cnt.tx_drop++; return true; }
    if (!ipf_pass_to_dc(&ipf_in, f, n)) return true;          /* an answer to an older program */
    if (!link_send(LINK_CH_ETH, f, n)) return false;
    dcside_trace(false, f, n);
    tracelog_eth(false, false, f, n);
    cnt.tx++; cnt.bytes += n; leds_dc_data++;
    return true;
}

static void free_cb(void *h, void *buf) { (void)h; free(buf); }

/* ---- the Dreamcast network (ipplan_model.h): the W5500 here, the BBA socket (wired.c) and a PPP
   call without its home address (ppp_srv.c) share 192.168.98.0/24; one Dreamcast uses one at a
   time, so what goes to an address there goes to the interface it was last heard on. ---- */
static struct netif *volatile dc_heard_nif;
/* The Dreamcast's TCP ports in this session (ipfilter_model.h, tcp_ports): TCP to it goes through only
   to them, so the answers to a program on the last interface or call (openMenu's fetches on the W5500
   before a game's serial call) are not handed to the next one. Started again when the Dreamcast
   comes on another interface, starts a call (ppp_srv.c) or asks DHCP for an address. */
static uint8_t *dc_ports;
uint8_t *dcside_ports(void) {
    if (!dc_ports) dc_ports = heap_caps_calloc(1, IPF_PORT_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return dc_ports;                          /* NULL (no PSRAM): no guard */
}
/* A new program on the Dreamcast reuses the old one's ports (KallistiOS starts at 1024 again):
   a connection of the box's own servers to the last program that is still in TIME_WAIT answers
   the new program's SYN with a bare ACK, the program resets it, and lwIP keeps the TIME_WAIT
   (RFC 1337): dccheck's update check stalled ~20 s after its own restart (2026-12-11). So a new
   session drops the box's TIME_WAIT connections towards the Dreamcast side. lwIP's thread. */
static void forget_dc_timewait(void *a) {
    (void)a;
    struct tcp_pcb *p = tcp_tw_pcbs, *nx;
    unsigned k = 0;
    for (; p; p = nx) {
        nx = p->next;
        if (!IP_IS_V4(&p->remote_ip)) continue;
        struct netif *n = ip4_route(ip_2_ip4(&p->remote_ip));
        if (n && (n == dc_heard_nif || n == dc_eth_netif() || n == wired_dc_netif())) { tcp_abort(p); k++; }
    }
    if (k) ESP_LOGI("dc_eth", "new Dreamcast session: %u old box connections in TIME_WAIT dropped", k);
}
void dcside_new_session(void) {
    ipf_ports_clear(dc_ports);
    tcpip_try_callback(forget_dc_timewait, NULL);      /* queued ahead of the new program's frames */
}
void dcside_heard(struct netif *n) {
    if (!n) return;
    if (n != dc_heard_nif) dcside_new_session();
    dc_heard_nif = n;
}
/* lwIP's routing hook (hooks/dcl_lwip_hooks.h; lwIP's thread) */
struct netif *dcside_route(const ip4_addr_t *dest) {
    if (!dest) return NULL;
    struct netif *n;
    if (!ipp_dc_host(lwip_ntohl(ip4_addr_get_u32(dest)))) {
        /* a fixed address of another network (dcfix.c): to the interface that Dreamcast is on, unless
           the address is this box's or a gateway's here (a Dreamcast set to the router's address
           must not take the router's traffic) */
        uint32_t d = ip4_addr_get_u32(dest);
        if (!d) return NULL;
        n = d == dc_eth_dc_ip() ? dc_eth_netif() : d == wired_dc_ip() ? wired_dc_netif() : NULL;
        if (!n) return NULL;
        struct netif *o;
        NETIF_FOREACH(o) if (ip4_addr_get_u32(netif_ip4_addr(o)) == d || (o != n && ip4_addr_get_u32(netif_ip4_gw(o)) == d)) return NULL;
        return netif_is_up(n) && netif_is_link_up(n) ? n : NULL;
    }
    n = dc_heard_nif;
    return n && netif_is_up(n) && netif_is_link_up(n) ? n : NULL;
}
/* an address a connected Dreamcast has: the Dreamcast network, or the fixed one it brought */
bool dcside_is_dc(uint32_t h) {
    if (ipp_dc_host(h)) return true;
    uint32_t a = lwip_htonl(h);
    return h && (a == dc_eth_dc_ip() || a == wired_dc_ip());
}
/* this box's MAC on a Ethernet interface (1 the cable's network, 2 the W5500 module). The chip's
   own Ethernet MAC is not there on the ESP32-S3 (two universal MACs: Wi-Fi and Bluetooth), so
   esp_read_mac(ESP_MAC_ETH) left 00:00:00:00:00:00, which the field log showed in every ARP answer:
   a locally administered one from the Wi-Fi MAC instead, different per interface. */
void dcside_mac(uint8_t mac[6], int which) {
    if (esp_read_mac(mac, ESP_MAC_ETH) == ESP_OK && (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) && !(mac[0] & 1)) return;
    uint8_t b[6] = { 0 };
    esp_read_mac(b, ESP_MAC_WIFI_STA);
    esp_derive_local_mac(mac, b);                /* 0x02 bit set: never a vendor's address */
    mac[5] = (uint8_t)(mac[5] + 0x10 * which);
}
/* NAT out for one interface, leaving the others as they are: ESP-IDF's esp_netif_napt_enable()
   switches NAT off on every other interface (with the BBA socket up, the cable's network lost its
   way out). lwIP's own call, under its lock. */
void dcside_nat_on(esp_netif_t *nif) {
    struct netif *n = (struct netif *)esp_netif_get_netif_impl(nif);
    if (!n) return;
    LOCK_TCPIP_CORE();
    ip_napt_enable_netif(n, 1);
    UNLOCK_TCPIP_CORE();
}
/* DHCP for the Dreamcast: .2-.99 (a fixed address at .100 and above never meets a lease); call with the server stopped */
void dcside_dhcp_pool(esp_netif_t *nif) {
    dhcps_lease_t l = { .enable = true };
    l.start_ip.addr = IPP_ESP(IPP_DHCP_FIRST);
    l.end_ip.addr = IPP_ESP(IPP_DHCP_LAST);
    esp_netif_dhcps_option(nif, ESP_NETIF_OP_SET, ESP_NETIF_REQUESTED_IP_ADDRESS, &l, sizeof l);
}

static void heard(const uint8_t *f, size_t n) {
    int64_t t = esp_timer_get_time();
    if (t - last_dc_us >= QUIET_US || ethtrace_is_discover(f, n)) dcside_trace_new();   /* a new session or program: trace it */
    dcside_trace(true, f, n);
    last_dc_us = t;   /* a computer on the cable's USB is not a Dreamcast session (DCNow!) */
    cnt.rx++; cnt.bytes += (uint32_t)n; leds_dc_data++;
}

/* a frame from the Dreamcast (link reader task) */
void eth_from_dc(const uint8_t *p, size_t n) {
    if (!eth_if || n < 14 || n > 1514) return;
    if (!link_eth_is_computer()) tracelog_eth(false, true, p, n);
    uint8_t *c = malloc(n);
    if (!c) { cnt.rx_drop++; return; }
    memcpy(c, p, n);
    if (!link_eth_is_computer()) {
        /* before the filter notes the frame's port: a new session starts with this frame */
        if (ethtrace_is_discover(c, n)) dcside_new_session();
        dcside_heard(dc_eth_netif());          /* replies for the Dreamcast network go here now */
        ipf_pass_from_dc(&ipf, c, n);
        struct netif *me = dc_eth_netif();
        if (me && dcnet_eth_frame(1, c, n, me->hwaddr)) {      /* this program is on DCNet */
            heard(c, n);
            free(c);
            return;
        }
    }
    ipf.public_ip = pubip_get(); ipf.dnat = dnat_rules();
    if (!ipf_ether(&ipf, c, n, (uint32_t)(esp_timer_get_time() / 1000))) { free(c); return; }
    if (!link_eth_is_computer()) {
        heard(c, n);
        /* a Dreamcast with a fixed address never asks DHCP: learn it from its frames */
        uint32_t h = dcf_src_ip(c, n, ETH_IP, IPP_MASK), a = lwip_htonl(h);
        if (h && a != lease_ip && !dcnet_eth_on(1)) {
            lease_ip = a;
            esp_ip4_addr_t ip = { .addr = a };
            snprintf(cnt.last_ip, sizeof cnt.last_ip, IPSTR, IP2STR(&ip));
            if (ipp_dc_host(h)) say_line("Ethernet: the Dreamcast uses " IPSTR " (a fixed address)", IP2STR(&ip));
            else say_line("Ethernet: the Dreamcast uses its fixed address " IPSTR " from another network: this box answers as its gateway and DNS (as DreamPi BBA Link)", IP2STR(&ip));
        }
    }
    else { cnt.rx++; cnt.bytes += (uint32_t)n; leds_dc_data++; }
    esp_netif_receive(eth_if, c, n, c);       /* lwIP frees it through free_cb */
}

uint32_t dc_eth_dc_ip(void) { return dcnet_eth_on(1) ? dc_eth_recent(QUIET_US) ? dcnet_eth_ip() : 0 : active ? lease_ip : 0; }
bool dc_eth_is_active(void) { return active; }
struct netif *dc_eth_netif(void) { return eth_if ? (struct netif *)esp_netif_get_netif_impl(eth_if) : NULL; }

static void on_lease(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg; (void)base; (void)id;
    const ip_event_ap_staipassigned_t *e = data;
    if (e->esp_netif != eth_if) return;
    cnt.leases++;
    lease_ip = e->ip.addr;
    snprintf(cnt.last_ip, sizeof cnt.last_ip, IPSTR, IP2STR(&e->ip));
    say_line("Ethernet: the Dreamcast got " IPSTR " by DHCP", IP2STR(&e->ip));
}

static void watch_task(void *arg) {
    (void)arg;
    for (;;) {
        dcfix_tick();                          /* both Dreamcast-side interfaces' frames through dcfix.c */
        bool now = link_is_up() && esp_timer_get_time() - last_dc_us < QUIET_US;
        if (now != active) {
            active = now;
            const char *m = now ? "Ethernet: the Dreamcast is sending" : "Ethernet: the Dreamcast has been quiet for 30 s";
            log_add("esp32", m, strlen(m));
            if (!now) tracelog_session_end();
        }
        static bool rep;                       /* DCNow! hears of the programs on this box's network */
        bool r = now && !dcnet_eth_on(1);
        if (r != rep) { rep = r; dcnow_set_online(1, r); }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

bool dc_eth_recent(int64_t us) { return esp_timer_get_time() - last_dc_us < us; }
uint32_t dc_eth_tx_drops(void) { return cnt.tx_drop; }

size_t eth_info_json(char *out, size_t cap) {
    char ip[16]; strlcpy(ip, cnt.last_ip, sizeof ip);
    if (dcnet_eth_on(1)) { esp_ip4_addr_t a = { .addr = dcnet_eth_ip() }; ip[0] = 0; if (a.addr) snprintf(ip, sizeof ip, IPSTR, IP2STR(&a)); }
    return (size_t)snprintf(out, cap,
        "{\"up\":%s,\"active\":%s,\"frames_in\":%lu,\"frames_out\":%lu,\"out_dropped\":%lu,\"in_dropped\":%lu,"
        "\"leases\":%lu,\"dc_ip\":\"%s\",\"ttl_fixed\":%lu,\"syn_dropped\":%lu,\"bytes\":%lu}",
        eth_if ? "true" : "false", active ? "true" : "false",
        (unsigned long)cnt.rx, (unsigned long)cnt.tx, (unsigned long)cnt.tx_drop, (unsigned long)cnt.rx_drop,
        (unsigned long)cnt.leases, ip, (unsigned long)ipf.ttl_fixed, (unsigned long)ipf.syn_dropped, (unsigned long)cnt.bytes);
}

void dc_eth_start(void) {
    static const esp_netif_ip_info_t ipi = {
        .ip      = { .addr = IPP_ESP(IPP_BOX) },
        .netmask = { .addr = IPP_ESP(IPP_MASK) },
        .gw      = { .addr = IPP_ESP(IPP_BOX) },
    };
    static esp_netif_driver_ifconfig_t drv;
    drv.handle = &drv;                         /* any non-NULL value */
    drv.transmit = tx_cb;
    drv.driver_free_rx_buffer = free_cb;
    esp_netif_inherent_config_t base = {
        .flags = (esp_netif_flags_t)(ESP_NETIF_DHCP_SERVER | ESP_NETIF_FLAG_AUTOUP),
        .ip_info = &ipi,
        .get_ip_event = 0, .lost_ip_event = 0,
        .if_key = "DC_ETH", .if_desc = "dcl_eth",
        .route_prio = 5,                       /* below Wi-Fi: never the way out */
    };
    dcside_mac(base.mac, 1);
    esp_netif_config_t cfg = { .base = &base, .driver = &drv, .stack = ESP_NETIF_NETSTACK_DEFAULT_ETH };
    eth_if = esp_netif_new(&cfg);
    if (!eth_if) { ESP_LOGE(TAG, "no memory for the interface"); return; }
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_AP_STAIPASSIGNED, on_lease, NULL));
    esp_netif_action_start(eth_if, NULL, 0, NULL);        /* adds the lwIP interface and starts the DHCP server */
    /* the MAC into lwIP's interface too: esp_netif copies base.mac only into its own record; an
       Ethernet driver's glue calls esp_netif_set_mac, this hand-made interface has none. Without
       this every ARP answer said 00:00:00:00:00:00, which KallistiOS takes as "not known yet": it
       asked again and again and never sent a packet (dccheck and openMenu over W5500, 2026-12-09) */
    esp_netif_set_mac(eth_if, base.mac);
    {
        struct netif *ln = esp_netif_get_netif_impl(eth_if);
        const uint8_t *m = ln ? ln->hwaddr : base.mac;
        say_line("Ethernet: this box is %02x:%02x:%02x:%02x:%02x:%02x on the Dreamcast network%s", m[0], m[1], m[2], m[3], m[4], m[5],
                 ln && !(m[0] | m[1] | m[2] | m[3] | m[4] | m[5]) ? " (ZERO: the Dreamcast cannot talk to it; please send this line)" : "");
    }

    /* hand out this box as DNS */
    esp_netif_dhcps_stop(eth_if);
    esp_netif_dns_info_t dns = { .ip = { .type = ESP_IPADDR_TYPE_V4, .u_addr.ip4.addr = IPP_ESP(IPP_BOX) } };
    esp_netif_set_dns_info(eth_if, ESP_NETIF_DNS_MAIN, &dns);
    dcside_dhcp_pool(eth_if);
    uint8_t offer = 1;                                    /* OFFER_DNS */
    esp_netif_dhcps_option(eth_if, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer, sizeof offer);
    esp_netif_dhcps_start(eth_if);

    dcside_nat_on(eth_if);                                /* NAT out through the Wi-Fi */
    ipf.dnr = ipf_in.dnr = dnsd_redirect_table();         /* every DNS question to this box (dnsd.c's switch) */
    ipf.dns_box = ipf_in.dns_box = ETH_IP;
    ipf.win_max = 8760;                  /* 6 full segments: below the cable W5500's 16 KB of frames (ipf__win) */
    ipf.tcp_ports = ipf_in.tcp_ports = dcside_ports();
    dnsd_set_listen(1, true, ETH_IP);
    dcnet_eth_port(1, dcnet_out);
    task_ext(watch_task, "dc_eth", 4096, NULL, 4, NULL);   /* 2 KB left 16 bytes (field log 2026-12-08: crash at start with openMenu) */
    ESP_LOGI(TAG, "Ethernet side up: 192.168.98.1/24, DHCP, NAT");
}
