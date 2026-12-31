/*
 * A real W5500 module on the ESP32's own SPI pins: the wired Ethernet port.
 *
 * The port finds its role by itself when a cable is plugged in:
 *   uplink  somebody on the wire answers DHCP (a router): the wired network becomes the way
 *           out, ahead of Wi-Fi.
 *   BBA     nobody answers within 10 s (a Dreamcast broadband adapter never does): this box
 *           is 192.168.98.1 (the Dreamcast network, shared with the cable: ipplan_model.h), hands out addresses and DNS, and routes the Dreamcast out through
 *           Wi-Fi with NAT, the same way as the cable's own network (dc_eth.c).
 *           With DCNet chosen a game that asks for an address gets it from DCNet instead, its
 *           frames going there and back as they are (dcnet.c, dcneteth_model.h).
 * Safety: a DHCP server on somebody's home network is harmful, so in the BBA role every frame
 * from another DHCP server sends the port straight back to the uplink role for a minute.
 *
 * Two ports with the same rules: the W5500 module (found at start, or not) and a USB Ethernet
 * adapter on the USB socket (usbeth.c, CDC-ECM, at any time). Each finds its role by itself, and
 * both can work at once: one the Dreamcast's socket, the other the way out (or both ways out).
 */
#include <stdlib.h>
#include "sdkconfig.h"
#include "app.h"
#include "ipplan_model.h"
#if CONFIG_DCL_W5500
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_eth.h"
#include "esp_eth_mac_spi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "nvs.h"
#include "ipfilter_model.h"
#include "ethtrace_model.h"
#include "dcfix_model.h"
#include "lwip/def.h"

#define BBA_IP        IPP_BOX                     /* 192.168.98.1: the Dreamcast network, shared with the cable (ipplan_model.h) */
#define DETECT_US     (10 * 1000000LL)            /* no DHCP answer for this long: BBA role */
#define HOLD_US       (60 * 1000000LL)            /* after seeing a foreign DHCP server */
#define QUIET_US      (30 * 1000000LL)

enum { R_OFF, R_DETECT, R_UPLINK, R_BBA };
static const char *const role_name[] = { "none", "detect", "uplink", "bba" };

/* Two ports, the same rules for both (owner, 2026-12-12): the W5500 module and a USB Ethernet
   adapter (usbeth.c), each the uplink or the BBA socket by itself, both at once (one the BBA
   socket, the other the way out). One BBA socket at a time: it is 192.168.98.1, the Dreamcast
   network; a second port that would be one waits as an uplink-in-waiting and says so. */
#define SEEN_MACS 4
typedef struct {
    const char *name;                             /* "wired port (W5500)" / "wired port (USB)" */
    const char *kind;                             /* "w5500" / "usb" */
    bool usb;
    esp_netif_t *up_if, *bba_if;
    esp_netif_t *volatile cur;                    /* where received frames go */
    volatile bool present, link_on, foreign_dhcp;
    volatile int mbit;                            /* the socket's speed: 10, 100, 0 not known (USB) */
    volatile int role;
    volatile int64_t last_dc_us;
    ipf_t ipf, ipf_in;
    uint32_t lease_ip;                            /* the Dreamcast's address (network order) */
    struct { uint32_t rx, tx, rx_drop, tx_drop, leases, to_bba, foreign; char ip[16]; } cnt;
    uint8_t seen_mac[SEEN_MACS][6];
    volatile int seen_macs;
    uint8_t own_mac[6];
} wport_t;

static wport_t P[2] = {
    { .name = "wired port (W5500)", .kind = "w5500", .usb = false, .last_dc_us = -QUIET_US * 2 },
    { .name = "wired port (USB)",   .kind = "usb",   .usb = true,  .last_dc_us = -QUIET_US * 2 },
};
static esp_eth_handle_t eth;                      /* the W5500 module (P[0]) */
bool usbeth_tx(const uint8_t *f, size_t n);

/* a frame out of the port. lwIP's thread and DCNet's task both send, and ESP-IDF's W5500 driver writes
   a frame in several steps (free room, write pointer, data, SEND) without a lock of its own */
static SemaphoreHandle_t txlk;
static bool port_tx(wport_t *p, const void *f, size_t n) {
    if (p->usb) return usbeth_tx(f, n);
    if (!eth || !txlk) return false;
    xSemaphoreTake(txlk, portMAX_DELAY);
    bool ok = esp_eth_transmit(eth, (void *)f, (uint32_t)n) == ESP_OK;
    xSemaphoreGive(txlk);
    return ok;
}

static wport_t *bba_port(void) { for (int i = 0; i < 2; i++) if (P[i].role == R_BBA) return &P[i]; return NULL; }

static void note_mac(wport_t *p, const uint8_t *src) {
    if (src[0] & 1 || !memcmp(src, p->own_mac, 6)) return;        /* multicast source: invalid; our own */
    int n = p->seen_macs;
    for (int i = 0; i < n; i++) if (!memcmp(p->seen_mac[i], src, 6)) return;
    if (n < SEEN_MACS) { memcpy(p->seen_mac[n], src, 6); p->seen_macs = n + 1; }
}

static void say_p(const wport_t *p, const char *m) { say_line("%s: %s", p->name, m); }

/* a DHCP server's packet (UDP from port 67) that isn't ours */
static bool is_dhcp_server_frame(const uint8_t *f, uint32_t n) {
    if (n < 14 + 20 + 8 || f[12] != 0x08 || f[13] != 0x00 || (f[14] >> 4) != 4 || f[23] != 17) return false;
    uint32_t ihl = (uint32_t)(f[14] & 15) * 4;
    if (ihl < 20 || n < 14 + ihl + 8) return false;
    if ((f[20] & 0x1F) || f[21]) return false;                     /* not the first fragment */
    return f[14 + ihl] == 0 && f[14 + ihl + 1] == 67;
}

/* a frame from a port; buf is malloc'ed and ours to free or pass on */
static esp_err_t port_in(wport_t *p, uint8_t *buf, uint32_t len) {
    esp_netif_t *to = p->cur;
    if (!to || len < 14 || len > 1514) { free(buf); p->cnt.rx_drop++; return ESP_OK; }
    if (p->role == R_DETECT) note_mac(p, buf + 6);
    if (to == p->bba_if) {
        if (is_dhcp_server_frame(buf, len)) { p->foreign_dhcp = true; p->cnt.foreign++; free(buf); return ESP_OK; }
        p->ipf.public_ip = pubip_get(); p->ipf.dnat = dnat_rules();
        tracelog_eth(true, true, buf, len);
        bool asks = ethtrace_is_discover(buf, len);
        int64_t t = esp_timer_get_time();
        if (asks) dcside_new_session();                                 /* before the filter notes the frame's port */
        if (asks || t - p->last_dc_us >= QUIET_US) dcside_trace_new();
        dcside_heard((struct netif *)esp_netif_get_netif_impl(p->bba_if));
        dcside_trace(true, buf, len);
        ipf_pass_from_dc(&p->ipf, buf, len);
        if (dcnet_eth_frame(2, buf, len, p->own_mac)) {                 /* this game is on DCNet */
            p->last_dc_us = t; leds_dc_data++; p->cnt.rx++;
            free(buf);
            return ESP_OK;
        }
        if (!ipf_ether(&p->ipf, buf, len, (uint32_t)(esp_timer_get_time() / 1000))) { free(buf); return ESP_OK; }
        p->last_dc_us = esp_timer_get_time(); leds_dc_data++;
        uint32_t h = dcf_src_ip(buf, len, BBA_IP, IPP_MASK), a = lwip_htonl(h);   /* a fixed address never asks DHCP: learn it from its frames */
        if (h && a != p->lease_ip && !dcnet_eth_on(2)) {
            p->lease_ip = a;
            esp_ip4_addr_t ip = { .addr = a };
            if (ipp_dc_host(h)) say_line("%s: the Dreamcast uses " IPSTR " (a fixed address)", p->name, IP2STR(&ip));
            else say_line("%s: the Dreamcast uses its fixed address " IPSTR " from another network: this box answers as its gateway and DNS (as DreamPi BBA Link)", p->name, IP2STR(&ip));
        }
        dcside_heard((struct netif *)esp_netif_get_netif_impl(p->bba_if));   /* replies for the Dreamcast network go here now */
    }
    p->cnt.rx++;
    return esp_netif_receive(to, buf, len, buf);                   /* lwIP frees it through free_cb */
}
static esp_err_t eth_in(esp_eth_handle_t h, uint8_t *buf, uint32_t len, void *priv) { (void)h; (void)priv; return port_in(&P[0], buf, len); }

static esp_err_t tx_cb(void *h, void *buf, size_t len) {
    wport_t *p = NULL;
    for (int i = 0; i < 2; i++) if (h == P[i].up_if || h == P[i].bba_if) p = &P[i];
    if (!p) return ESP_OK;
    if (h == p->bba_if) {
        if (p->role != R_BBA) { p->cnt.tx_drop++; return ESP_OK; }
        p->ipf_in.public_ip = pubip_get(); p->ipf_in.dnat = dnat_rules();
        if (!ipf_ether_to_dc(&p->ipf_in, buf, len)) return ESP_OK;      /* an older session's TCP (ipfilter_model.h) */
        tracelog_eth(true, false, buf, len);
        if (esp_timer_get_time() - p->last_dc_us < QUIET_US) dcside_trace(false, buf, len);
        leds_dc_data++;
    }
    if (!port_tx(p, buf, len)) { p->cnt.tx_drop++; return ESP_OK; }
    p->cnt.tx++;
    return ESP_OK;
}
/* a frame from DCNet (dcnet.c's task); false = no room now, it comes again */
static bool dcnet_out(const uint8_t *f, size_t n) {
    wport_t *p = bba_port();
    if (!p || !p->link_on) return true;
    if (!ipf_pass_to_dc(&p->ipf_in, f, n)) return true;                 /* an answer to an older program */
    if (!port_tx(p, f, n)) return false;
    dcside_trace(false, f, n);
    tracelog_eth(true, false, f, n);
    p->cnt.tx++; leds_dc_data++;
    return true;
}

static void free_cb(void *h, void *buf) { (void)h; free(buf); }

static void on_eth(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg; (void)base;
    if (!eth || *(esp_eth_handle_t *)data != eth) return;
    if (id == ETHERNET_EVENT_CONNECTED) { eth_speed_t v; P[0].mbit = esp_eth_ioctl(eth, ETH_CMD_G_SPEED, &v) != ESP_OK ? 0 : v == ETH_SPEED_100M ? 100 : v == ETH_SPEED_10M ? 10 : 0; P[0].link_on = true; }
    else if (id == ETHERNET_EVENT_DISCONNECTED || id == ETHERNET_EVENT_STOP) P[0].link_on = false;
}

bool wired_dc_active(void) { wport_t *p = bba_port(); return p && esp_timer_get_time() - p->last_dc_us < QUIET_US; }
bool wired_dc_recent(int64_t us) { wport_t *p = bba_port(); return p && esp_timer_get_time() - p->last_dc_us < us; }
uint32_t wired_dc_ip(void) { wport_t *p = bba_port(); return !p ? 0 : dcnet_eth_on(2) ? wired_dc_active() ? dcnet_eth_ip() : 0 : p->lease_ip; }
struct netif *wired_dc_netif(void) {
    wport_t *p = bba_port();
    esp_netif_t *n = p ? p->bba_if : P[0].bba_if ? P[0].bba_if : P[1].bba_if;
    return n ? (struct netif *)esp_netif_get_netif_impl(n) : NULL;
}

static void on_lease(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg; (void)base; (void)id;
    const ip_event_ap_staipassigned_t *e = data;
    for (int i = 0; i < 2; i++) {
        wport_t *p = &P[i];
        if (!p->bba_if || e->esp_netif != p->bba_if) continue;
        p->cnt.leases++;
        p->lease_ip = e->ip.addr;
        say_line("%s: the Dreamcast's broadband adapter got " IPSTR " by DHCP", p->name, IP2STR(&e->ip));
    }
}

static void up_on(wport_t *p) {
    esp_netif_action_start(p->up_if, NULL, 0, NULL);
    esp_netif_set_mac(p->up_if, p->own_mac);                       /* into lwIP's interface too (dc_eth.c says why) */
    esp_netif_action_connected(p->up_if, NULL, 0, NULL);           /* starts the DHCP client */
    p->cur = p->up_if;
}

static void up_off(wport_t *p) {
    p->cur = NULL;
    esp_netif_action_disconnected(p->up_if, NULL, 0, NULL);
    esp_netif_action_stop(p->up_if, NULL, 0, NULL);
}

static void bba_on(wport_t *p) {
    esp_netif_action_start(p->bba_if, NULL, 0, NULL);              /* AUTOUP: also starts the DHCP server */
    esp_netif_set_mac(p->bba_if, p->own_mac);                      /* into lwIP's interface too (dc_eth.c says why) */
    esp_netif_dhcps_stop(p->bba_if);
    esp_netif_dns_info_t dns = { .ip = { .type = ESP_IPADDR_TYPE_V4, .u_addr.ip4.addr = IPP_ESP(IPP_BOX) } };
    esp_netif_set_dns_info(p->bba_if, ESP_NETIF_DNS_MAIN, &dns);
    dcside_dhcp_pool(p->bba_if);
    uint8_t offer = 1;                                             /* OFFER_DNS */
    esp_netif_dhcps_option(p->bba_if, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer, sizeof offer);
    esp_netif_dhcps_start(p->bba_if);
    dcside_nat_on(p->bba_if);                                      /* not esp_netif_napt_enable: that turns the cable's NAT off */
    dnsd_set_listen(2, true, BBA_IP);
    p->ipf.dnr = p->ipf_in.dnr = dnsd_redirect_table();            /* every DNS question to this box (dnsd.c's switch) */
    p->ipf.dns_box = p->ipf_in.dns_box = BBA_IP;
    p->ipf.tcp_ports = p->ipf_in.tcp_ports = dcside_ports();
    p->foreign_dhcp = false;
    p->cur = p->bba_if;
}

/* DCNow! hears of the games on this box's network */
static void dcnow_tell(bool on) {
    static bool told;
    if (on != told) { told = on; dcnow_set_online(2, on); }
}

static void bba_off(wport_t *p) {
    p->cur = NULL;
    dcnet_eth_gone(2);
    dnsd_set_listen(2, false, BBA_IP);
    dcnow_tell(false);
    esp_netif_action_stop(p->bba_if, NULL, 0, NULL);
}

static void all_off(wport_t *p) {
    if (p->role == R_BBA) bba_off(p);
    else if (p->role == R_DETECT || p->role == R_UPLINK) up_off(p);
    p->role = R_OFF;
}

/* the BBA role, unless the other port already is the BBA socket */
static bool to_bba(wport_t *p, const char *why) {
    wport_t *o = &P[p == &P[0] ? 1 : 0];
    if (o->role == R_BBA) return false;
    up_off(p); bba_on(p); p->role = R_BBA; p->cnt.to_bba++;
    strlcpy(p->cnt.ip, "192.168.98.1", sizeof p->cnt.ip);
    say_p(p, why);
    return true;
}

static void step(wport_t *p, int64_t t, int64_t *t_role, int64_t *hold_until, bool *dc_active) {
    if (!p->link_on) {
        if (p->role != R_OFF) { all_off(p); *dc_active = false; p->cnt.ip[0] = 0; say_p(p, "cable unplugged"); }
        return;
    }
    esp_netif_ip_info_t ip = { 0 };
    switch (p->role) {
    case R_OFF:
        p->seen_macs = 0;
        up_on(p); p->role = R_DETECT; *t_role = t;
        say_p(p, "cable plugged in, asking for an address");
        break;
    case R_DETECT:
        esp_netif_get_ip_info(p->up_if, &ip);
        if (ip.ip.addr) {
            p->role = R_UPLINK;
            snprintf(p->cnt.ip, sizeof p->cnt.ip, IPSTR, IP2STR(&ip.ip));
            say_line("%s: uplink, address %s; this network is now a way out", p->name, p->cnt.ip);
        } else if (t > *hold_until && p->seen_macs == 1 && ipp_sega_mac(p->seen_mac[0])) {
            if (!to_bba(p, "a Dreamcast network adapter (SEGA MAC 00:D0:F1) is on this cable: handing out 192.168.98.2-.99")) {
                static int64_t said; if (t - said > 60000000LL) { said = t; say_p(p, "a Dreamcast network adapter is on this cable, but the other wired port is already the Dreamcast's socket: one at a time"); }
            }
        } else if (t - *t_role > DETECT_US && t > *hold_until && p->seen_macs >= 2) {
            static int64_t said2[2];
            int i = p == &P[0] ? 0 : 1;
            if (t - said2[i] > 60000000LL) { said2[i] = t; say_p(p, "several devices on this cable but no DHCP answer yet: a network, not a Dreamcast; still asking for an address"); }
        } else if (t - *t_role > DETECT_US && t > *hold_until) {
            if (!to_bba(p, "nobody answered DHCP, so this is the Dreamcast's broadband adapter: handing out 192.168.98.2-.99")) {
                static int64_t said3; if (t - said3 > 60000000LL) { said3 = t; say_p(p, "nobody answers DHCP here, but the other wired port is already the Dreamcast's socket: still asking for an address"); }
            }
        }
        break;
    case R_UPLINK:
        esp_netif_get_ip_info(p->up_if, &ip);
        if (!ip.ip.addr) { p->role = R_DETECT; *t_role = t; p->cnt.ip[0] = 0; say_p(p, "the address is gone, asking again"); }
        break;
    case R_BBA:
        if (p->foreign_dhcp) {
            bba_off(p); *dc_active = false;
            p->seen_macs = 0;
            up_on(p); p->role = R_DETECT; *t_role = t; *hold_until = t + HOLD_US; p->cnt.ip[0] = 0;
            say_p(p, "another DHCP server is on this cable, so it is a network, not a Dreamcast: back to uplink");
            break;
        }
        {
            bool now = t - p->last_dc_us < QUIET_US;
            if (now != *dc_active) {
                *dc_active = now;
                say_p(p, now ? "the Dreamcast's broadband adapter is sending" : "the Dreamcast's broadband adapter has been quiet for 30 s");
                if (!now) tracelog_session_end();
            }
            dcnow_tell(now && !dcnet_eth_on(2));
        }
        break;
    }
}

static void manager(void *arg) {
    (void)arg;
    int64_t t_role[2] = { 0 }, hold_until[2] = { 0 };
    bool dc_active[2] = { false };
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(250));
        int64_t t = esp_timer_get_time();
        for (int i = 0; i < 2; i++) if (P[i].up_if) step(&P[i], t, &t_role[i], &hold_until[i], &dc_active[i]);
    }
}

bool wired_uplink_up(void) { return P[0].role == R_UPLINK || P[1].role == R_UPLINK; }

/* the USB adapter (usbeth.c): attached with its own MAC address, its link, its frames */
void wired_usb_attach(const uint8_t mac[6], bool on) {
    wport_t *p = &P[1];
    if (!p->up_if) return;
    if (on) {
        memcpy(p->own_mac, mac, 6);                   /* the adapter passes frames for its own address */
        p->present = true;
        say_line("%s: USB Ethernet adapter %02x:%02x:%02x:%02x:%02x:%02x, waiting for a cable",
                 p->name, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        p->link_on = false; p->present = false;
        say_p(p, "USB Ethernet adapter unplugged");
    }
}
void wired_usb_link(bool on) { if (P[1].present) P[1].link_on = on; }
void wired_usb_frame(uint8_t *buf, uint32_t len) { if (P[1].present) port_in(&P[1], buf, len); else free(buf); }
bool wired_usb_wanted(void) { return P[1].up_if && P[1].bba_if && !P[1].present; }

/* the page's experiment: the module's SPI clock 40 MHz instead of CONFIG_DCL_W5500_MHZ (the pins
   are the ESP32-S3's native SPI pins; short wires needed). Used from the next start. */
static bool w5_40;
bool wired_fast(void) { return w5_40; }
void wired_set_fast(bool on) {
    if (on == w5_40) return;
    w5_40 = on;
    nvs_handle_t h;
    if (nvs_open("dcl", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "w5_40", on); nvs_commit(h); nvs_close(h); }
    say_p(&P[0], on ? "the W5500 module at 40 MHz after the next restart" : "the W5500 module at its normal clock after the next restart");
}

static size_t port_json(const wport_t *p, char *out, size_t cap) {
    return (size_t)snprintf(out, cap,
        "{\"kind\":\"%s\",\"present\":%s,\"link\":%s,\"role\":\"%s\",\"ip\":\"%s\",\"frames_in\":%lu,\"frames_out\":%lu,"
        "\"in_dropped\":%lu,\"out_dropped\":%lu,\"leases\":%lu,\"other_dhcp_seen\":%lu,\"mbit\":%d}",
        p->kind, p->present ? "true" : "false", p->link_on ? "true" : "false", role_name[p->role], p->cnt.ip,
        (unsigned long)p->cnt.rx, (unsigned long)p->cnt.tx, (unsigned long)p->cnt.rx_drop, (unsigned long)p->cnt.tx_drop,
        (unsigned long)p->cnt.leases, (unsigned long)p->cnt.foreign, p->link_on ? p->mbit : 0);
}
/* the page: "present"/"role" for the whole (a BBA socket first, then an uplink), each port in "ports" */
size_t wired_info_json(char *out, size_t cap) {
    const wport_t *m = bba_port();
    if (!m) m = P[0].role == R_UPLINK ? &P[0] : P[1].role == R_UPLINK ? &P[1] : P[0].present ? &P[0] : &P[1];
    size_t k = (size_t)snprintf(out, cap, "{\"present\":%s,\"kind\":\"%s\",\"role\":\"%s\",\"link\":%s,\"ip\":\"%s\",\"fast\":%s,\"mhz\":%d,\"ports\":[",
        (P[0].present || P[1].present) ? "true" : "false", m->present ? m->kind : "none", role_name[m->role], m->link_on ? "true" : "false",
        m->cnt.ip, w5_40 ? "true" : "false", w5_40 ? 40 : CONFIG_DCL_W5500_MHZ);
    bool first = true;
    for (int i = 0; i < 2 && k < cap; i++) {
        if (!P[i].present) continue;
        if (!first && k + 1 < cap) out[k++] = ',';
        first = false;
        k += port_json(&P[i], out + k, cap - k);
    }
    if (k + 3 < cap) { out[k++] = ']'; out[k++] = '}'; out[k] = 0; }
    return k;
}

static esp_netif_t *make_netif(wport_t *p, bool server, const uint8_t mac[6]) {
    static const esp_netif_ip_info_t ipi = {
        .ip      = { .addr = IPP_ESP(IPP_BOX) },
        .netmask = { .addr = IPP_ESP(IPP_MASK) },
        .gw      = { .addr = IPP_ESP(IPP_BOX) },
    };
    static esp_netif_driver_ifconfig_t drv[2][2];
    int pi = p == &P[0] ? 0 : 1;
    esp_netif_driver_ifconfig_t *d = &drv[pi][server];
    d->transmit = tx_cb;
    d->driver_free_rx_buffer = free_cb;
    esp_netif_inherent_config_t base = { 0 };
    if (server) {
        base.flags = (esp_netif_flags_t)(ESP_NETIF_DHCP_SERVER | ESP_NETIF_FLAG_AUTOUP);
        base.ip_info = &ipi;
        base.if_key = pi ? "USB_BBA" : "WIRED_BBA"; base.if_desc = pi ? "dcl_ubba" : "dcl_bba";
        base.route_prio = 4;                        /* never the way out */
    } else {
        base.flags = (esp_netif_flags_t)(ESP_NETIF_DHCP_CLIENT | ESP_NETIF_FLAG_GARP | ESP_NETIF_FLAG_EVENT_IP_MODIFIED);
        base.get_ip_event = IP_EVENT_ETH_GOT_IP;
        base.lost_ip_event = IP_EVENT_ETH_LOST_IP;
        base.if_key = pi ? "USB_UP" : "WIRED_UP"; base.if_desc = pi ? "dcl_usbeth" : "dcl_wired";
        base.route_prio = pi ? 140 : 150;           /* both ahead of Wi-Fi (100) */
    }
    memcpy(base.mac, mac, 6);
    esp_netif_config_t cfg = { .base = &base, .driver = d, .stack = ESP_NETIF_NETSTACK_DEFAULT_ETH };
    esp_netif_t *n = esp_netif_new(&cfg);
    d->handle = n;                                  /* tx_cb tells the interfaces apart by this */
    if (n) esp_netif_set_driver_config(n, d);
    return n;
}

void wired_start(void) {
    char m[200];
    txlk = xSemaphoreCreateMutex();
    dcnet_eth_port(2, dcnet_out);
    {   nvs_handle_t h; uint8_t v = 0;
        if (nvs_open("dcl", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "w5_40", &v); nvs_close(h); }
        w5_40 = v; }
    uint8_t addr[6];
    dcside_mac(addr, 2);
    addr[0] |= 0x02;                                /* locally administered: not the cable network's address */
    addr[5] ^= 0x55;
    memcpy(P[0].own_mac, addr, 6);
    uint8_t uaddr[6];                               /* the USB port's interfaces until an adapter gives its own */
    memcpy(uaddr, addr, 6); uaddr[5] ^= 0x0F;
    memcpy(P[1].own_mac, uaddr, 6);

    /* the USB port's interfaces always (an adapter can come at any time: usbeth.c) */
    P[1].up_if = make_netif(&P[1], false, uaddr);
    P[1].bba_if = make_netif(&P[1], true, uaddr);
    if (!P[1].up_if || !P[1].bba_if) { P[1].up_if = P[1].bba_if = NULL; say_p(&P[1], "no memory for the interfaces"); }

    spi_bus_config_t bus = {
        .miso_io_num = CONFIG_DCL_W5500_MISO, .mosi_io_num = CONFIG_DCL_W5500_MOSI,
        .sclk_io_num = CONFIG_DCL_W5500_SCLK, .quadwp_io_num = -1, .quadhd_io_num = -1,
    };
    bool spi_ok = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) == ESP_OK;
    if (!spi_ok) say_p(&P[0], "the SPI bus could not be set up");
    if (spi_ok) {
        gpio_set_pull_mode(CONFIG_DCL_W5500_MISO, GPIO_PULLUP_ONLY);   /* no module: reads as ff, the chip check fails cleanly */
        gpio_install_isr_service(0);                                    /* fine if it is already there */
        spi_device_interface_config_t dev = {
            .mode = 0, .clock_speed_hz = (w5_40 ? 40 : CONFIG_DCL_W5500_MHZ) * 1000000, .queue_size = 20,
            .spics_io_num = CONFIG_DCL_W5500_CS,
        };
        eth_w5500_config_t wc = ETH_W5500_DEFAULT_CONFIG(SPI2_HOST, &dev);
        wc.int_gpio_num = CONFIG_DCL_W5500_INT;
        if (CONFIG_DCL_W5500_INT < 0) wc.poll_period_ms = 5;
        eth_mac_config_t mc = ETH_MAC_DEFAULT_CONFIG();
        eth_phy_config_t pc = ETH_PHY_DEFAULT_CONFIG();
        pc.reset_gpio_num = -1;
        esp_eth_mac_t *mac = esp_eth_mac_new_w5500(&wc, &mc);
        esp_eth_phy_t *phy = esp_eth_phy_new_w5500(&pc);
        esp_eth_config_t ec = ETH_DEFAULT_CONFIG(mac, phy);
        if (!mac || !phy || esp_eth_driver_install(&ec, &eth) != ESP_OK) {
            if (mac) mac->del(mac);
            if (phy) phy->del(phy);
            spi_bus_free(SPI2_HOST);
            eth = NULL;
            int k = snprintf(m, sizeof m, "wired port: no W5500 module found (clock GPIO%d, MOSI %d, MISO %d, CS %d); a USB Ethernet adapter on the USB socket can be a wired port",
                             CONFIG_DCL_W5500_SCLK, CONFIG_DCL_W5500_MOSI, CONFIG_DCL_W5500_MISO, CONFIG_DCL_W5500_CS);
            log_add("esp32", m, (size_t)k);
        }
    }
    if (eth) {
        esp_eth_ioctl(eth, ETH_CMD_S_MAC_ADDR, addr);
        P[0].up_if = make_netif(&P[0], false, addr);
        P[0].bba_if = make_netif(&P[0], true, addr);
        if (!P[0].up_if || !P[0].bba_if) { say_p(&P[0], "no memory for the interfaces"); P[0].up_if = P[0].bba_if = NULL; }
        else esp_eth_update_input_path(eth, eth_in, NULL);
    }
    esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_eth, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_AP_STAIPASSIGNED, on_lease, NULL);
    task_ext(manager, "wired", 4096, NULL, 5, NULL);
    if (!eth || !P[0].up_if) return;
    P[0].present = true;
    if (esp_eth_start(eth) != ESP_OK) { say_p(&P[0], "the W5500 did not start"); return; }
    int k = snprintf(m, sizeof m, "wired port (W5500): module found (%02x:%02x:%02x:%02x:%02x:%02x), waiting for a cable",
                     addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
    log_add("esp32", m, (size_t)k);
}
#else
bool wired_uplink_up(void) { return false; }
uint32_t wired_dc_ip(void) { return 0; }
bool wired_dc_active(void) { return false; }
bool wired_dc_recent(int64_t us) { (void)us; return false; }
struct netif *wired_dc_netif(void) { return NULL; }
size_t wired_info_json(char *out, size_t cap) { return (size_t)snprintf(out, cap, "{\"present\":false}"); }
void wired_start(void) { }
void wired_usb_attach(const uint8_t mac[6], bool on) { (void)mac; (void)on; }
void wired_usb_link(bool on) { (void)on; }
void wired_usb_frame(uint8_t *buf, uint32_t len) { (void)len; free(buf); }
bool wired_usb_wanted(void) { return false; }
#endif
