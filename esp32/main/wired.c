/*
 * A real W5500 module on the ESP32's own SPI pins: the wired Ethernet port.
 *
 * The port finds its role by itself when a cable is plugged in:
 *   uplink  somebody on the wire answers DHCP (a router): the wired network becomes the way
 *           out, ahead of Wi-Fi.
 *   BBA     nobody answers within 10 s (a Dreamcast broadband adapter never does): this box
 *           is 192.168.98.1 (the Dreamcast network, shared with the cable: ipplan_model.h), hands out addresses and DNS, and routes the Dreamcast out through
 *           Wi-Fi with NAT, the same way as the cable's own network (dc_eth.c).
 * Safety: a DHCP server on somebody's home network is harmful, so in the BBA role every frame
 * from another DHCP server sends the port straight back to the uplink role for a minute.
 *
 * Without a module on the pins the driver's chip check fails at start; the port then waits for a
 * USB Ethernet adapter on the USB socket instead (usbeth.c, CDC-ECM): the same roles, the same
 * rules. One port at a time: a module found at start keeps the port.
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

static esp_eth_handle_t eth;
static volatile bool via_usb;                     /* the port is a USB Ethernet adapter (usbeth.c) */
bool usbeth_tx(const uint8_t *f, size_t n);
static esp_netif_t *up_if, *bba_if;
static esp_netif_t *volatile cur;                 /* where received frames go */
static volatile bool present, link_on, foreign_dhcp;
static volatile int role = R_OFF;
static volatile int64_t last_dc_us = -QUIET_US * 2;
static ipf_t ipf, ipf_in;
static uint32_t lease_ip;                         /* the Dreamcast's address (network order): DHCP lease, or learnt from its frames */
static struct { uint32_t rx, tx, rx_drop, tx_drop, leases, to_bba, foreign; char ip[16]; } cnt;
/* devices seen on the cable while finding the role: a Dreamcast's BBA is one device; a home
   network shows several (router, others), and must never get our DHCP server */
#define SEEN_MACS 4
static uint8_t seen_mac[SEEN_MACS][6];
static volatile int seen_macs;
static uint8_t own_mac[6];
static void note_mac(const uint8_t *src) {
    if (src[0] & 1 || !memcmp(src, own_mac, 6)) return;           /* multicast source: invalid; our own */
    int n = seen_macs;
    for (int i = 0; i < n; i++) if (!memcmp(seen_mac[i], src, 6)) return;
    if (n < SEEN_MACS) { memcpy(seen_mac[n], src, 6); seen_macs = n + 1; }
}

static void say(const char *m) { log_add("esp32", m, strlen(m)); }

/* a DHCP server's packet (UDP from port 67) that isn't ours */
static bool is_dhcp_server_frame(const uint8_t *f, uint32_t n) {
    if (n < 14 + 20 + 8 || f[12] != 0x08 || f[13] != 0x00 || (f[14] >> 4) != 4 || f[23] != 17) return false;
    uint32_t ihl = (uint32_t)(f[14] & 15) * 4;
    if (ihl < 20 || n < 14 + ihl + 8) return false;
    if ((f[20] & 0x1F) || f[21]) return false;                     /* not the first fragment */
    return f[14 + ihl] == 0 && f[14 + ihl + 1] == 67;
}

/* the driver's receive path (its own task); buf is malloc'ed and ours to free or pass on */
static esp_err_t eth_in(esp_eth_handle_t h, uint8_t *buf, uint32_t len, void *priv) {
    (void)h; (void)priv;
    esp_netif_t *to = cur;
    if (!to || len < 14 || len > 1514) { free(buf); cnt.rx_drop++; return ESP_OK; }
    if (role == R_DETECT) note_mac(buf + 6);
    if (to == bba_if) {
        if (is_dhcp_server_frame(buf, len)) { foreign_dhcp = true; cnt.foreign++; free(buf); return ESP_OK; }
        ipf.public_ip = pubip_get(); ipf.dnat = dnat_rules();
        tracelog_eth(true, true, buf, len);
        if (ethtrace_is_discover(buf, len)) dcside_new_session();       /* before the filter notes the frame's port */
        dcside_heard((struct netif *)esp_netif_get_netif_impl(bba_if));
        if (!ipf_ether(&ipf, buf, len, (uint32_t)(esp_timer_get_time() / 1000))) { free(buf); return ESP_OK; }
        last_dc_us = esp_timer_get_time(); leds_dc_data++;
        uint32_t h = dcf_src_ip(buf, len, BBA_IP, IPP_MASK), a = lwip_htonl(h);   /* a fixed address never asks DHCP: learn it from its frames */
        if (h && a != lease_ip) {
            lease_ip = a;
            esp_ip4_addr_t ip = { .addr = a };
            if (ipp_dc_host(h)) say_line("wired port: the Dreamcast uses " IPSTR " (a fixed address)", IP2STR(&ip));
            else say_line("wired port: the Dreamcast uses its fixed address " IPSTR " from another network: this box answers as its gateway and DNS (as DreamPi BBA Link)", IP2STR(&ip));
        }
        dcside_heard((struct netif *)esp_netif_get_netif_impl(bba_if));   /* replies for the Dreamcast network go here now */
    }
    cnt.rx++;
    return esp_netif_receive(to, buf, len, buf);                   /* lwIP frees it through free_cb */
}

static esp_err_t tx_cb(void *h, void *buf, size_t len) {
    if (h == bba_if) {
        if (role != R_BBA) { cnt.tx_drop++; return ESP_OK; }
        ipf_in.public_ip = pubip_get(); ipf_in.dnat = dnat_rules();
        if (!ipf_ether_to_dc(&ipf_in, buf, len)) return ESP_OK;         /* an older session's TCP (ipfilter_model.h) */
        tracelog_eth(true, false, buf, len);
        leds_dc_data++;
    }
    bool sent = via_usb ? usbeth_tx(buf, len) : (eth && esp_eth_transmit(eth, buf, (uint32_t)len) == ESP_OK);
    if (!sent) { cnt.tx_drop++; return ESP_OK; }
    cnt.tx++;
    return ESP_OK;
}

static void free_cb(void *h, void *buf) { (void)h; free(buf); }

static void on_eth(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg; (void)base;
    if (!eth || *(esp_eth_handle_t *)data != eth) return;
    if (id == ETHERNET_EVENT_CONNECTED) link_on = true;
    else if (id == ETHERNET_EVENT_DISCONNECTED || id == ETHERNET_EVENT_STOP) link_on = false;
}

bool wired_dc_active(void) { return role == R_BBA && esp_timer_get_time() - last_dc_us < QUIET_US; }
uint32_t wired_dc_ip(void) { return role == R_BBA ? lease_ip : 0; }
struct netif *wired_dc_netif(void) { return bba_if ? (struct netif *)esp_netif_get_netif_impl(bba_if) : NULL; }

static void on_lease(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg; (void)base; (void)id;
    const ip_event_ap_staipassigned_t *e = data;
    if (e->esp_netif != bba_if) return;
    cnt.leases++;
    lease_ip = e->ip.addr;
    say_line("wired port: the Dreamcast's broadband adapter got " IPSTR " by DHCP", IP2STR(&e->ip));
}

static void up_on(void) {
    esp_netif_action_start(up_if, NULL, 0, NULL);
    esp_netif_set_mac(up_if, own_mac);                             /* into lwIP's interface too (dc_eth.c says why) */
    esp_netif_action_connected(up_if, NULL, 0, NULL);              /* starts the DHCP client */
    cur = up_if;
}

static void up_off(void) {
    cur = NULL;
    esp_netif_action_disconnected(up_if, NULL, 0, NULL);
    esp_netif_action_stop(up_if, NULL, 0, NULL);
}

static void bba_on(void) {
    esp_netif_action_start(bba_if, NULL, 0, NULL);                 /* AUTOUP: also starts the DHCP server */
    esp_netif_set_mac(bba_if, own_mac);                            /* into lwIP's interface too (dc_eth.c says why) */
    esp_netif_dhcps_stop(bba_if);
    esp_netif_dns_info_t dns = { .ip = { .type = ESP_IPADDR_TYPE_V4, .u_addr.ip4.addr = IPP_ESP(IPP_BOX) } };
    esp_netif_set_dns_info(bba_if, ESP_NETIF_DNS_MAIN, &dns);
    dcside_dhcp_pool(bba_if);
    uint8_t offer = 1;                                             /* OFFER_DNS */
    esp_netif_dhcps_option(bba_if, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer, sizeof offer);
    esp_netif_dhcps_start(bba_if);
    dcside_nat_on(bba_if);                                         /* not esp_netif_napt_enable: that turns the cable's NAT off */
    dnsd_set_listen(2, true, BBA_IP);
    ipf.dnr = ipf_in.dnr = dnsd_redirect_table();                  /* every DNS question to this box (dnsd.c's switch) */
    ipf.dns_box = ipf_in.dns_box = BBA_IP;
    ipf.tcp_ports = ipf_in.tcp_ports = dcside_ports();
    foreign_dhcp = false;
    cur = bba_if;
}

static void bba_off(void) {
    cur = NULL;
    dnsd_set_listen(2, false, BBA_IP);
    dcnow_set_online(2, false);
    esp_netif_action_stop(bba_if, NULL, 0, NULL);
}

static void all_off(void) {
    if (role == R_BBA) bba_off();
    else if (role == R_DETECT || role == R_UPLINK) up_off();
    role = R_OFF;
}

/* the USB adapter (usbeth.c): attached with its own MAC address, its link, its frames */
static uint8_t w5_mac[6];
void wired_usb_attach(const uint8_t mac[6], bool on) {
    if (eth) {                                        /* the W5500 module has the port */
        if (on) say("wired port: a USB Ethernet adapter is plugged in, but the W5500 module is the wired port: the adapter is not used");
        return;
    }
    if (on) {
        memcpy(own_mac, mac, 6);                      /* the adapter passes frames for its own address */
        via_usb = true; present = true;
        say_line("wired port: USB Ethernet adapter %02x:%02x:%02x:%02x:%02x:%02x, waiting for a cable",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        link_on = false; present = false;
        say("wired port: USB Ethernet adapter unplugged");
    }
}
void wired_usb_link(bool on) { if (via_usb) link_on = on; }
void wired_usb_frame(uint8_t *buf, uint32_t len) { if (via_usb) eth_in(NULL, buf, len, NULL); else free(buf); }
bool wired_usb_wanted(void) { return !eth && up_if && bba_if; }

static void manager(void *arg) {
    (void)arg;
    int64_t t_role = 0, hold_until = 0;
    bool dc_active = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(250));
        int64_t t = esp_timer_get_time();
        if (!link_on) {
            if (role != R_OFF) { all_off(); dc_active = false; cnt.ip[0] = 0; say("wired port: cable unplugged"); }
            continue;
        }
        esp_netif_ip_info_t ip = { 0 };
        switch (role) {
        case R_OFF:
            seen_macs = 0;
            up_on(); role = R_DETECT; t_role = t;
            say("wired port: cable plugged in, asking for an address");
            break;
        case R_DETECT:
            esp_netif_get_ip_info(up_if, &ip);
            if (ip.ip.addr) {
                role = R_UPLINK;
                snprintf(cnt.ip, sizeof cnt.ip, IPSTR, IP2STR(&ip.ip));
                char m[120];
                int k = snprintf(m, sizeof m, "wired port: uplink, address %s; the wired network is now the way out", cnt.ip);
                log_add("esp32", m, (size_t)k);
            } else if (t > hold_until && seen_macs == 1 && ipp_sega_mac(seen_mac[0])) {
                up_off(); bba_on(); role = R_BBA; cnt.to_bba++;          /* SEGA's MAC block: a Dreamcast's adapter, no 10 s wait */
                strlcpy(cnt.ip, "192.168.98.1", sizeof cnt.ip);
                say("wired port: a Dreamcast network adapter (SEGA MAC 00:D0:F1) is on this cable: handing out 192.168.98.2-.99");
            } else if (t - t_role > DETECT_US && t > hold_until && seen_macs >= 2) {
                static int64_t said;
                if (t - said > 60000000LL) { said = t; say("wired port: several devices on this cable but no DHCP answer yet: a network, not a Dreamcast; still asking for an address"); }
            } else if (t - t_role > DETECT_US && t > hold_until) {
                up_off(); bba_on(); role = R_BBA; cnt.to_bba++;
                strlcpy(cnt.ip, "192.168.98.1", sizeof cnt.ip);
                say("wired port: nobody answered DHCP, so this is the Dreamcast's broadband adapter: handing out 192.168.98.2-.99");
            }
            break;
        case R_UPLINK:
            esp_netif_get_ip_info(up_if, &ip);
            if (!ip.ip.addr) { role = R_DETECT; t_role = t; cnt.ip[0] = 0; say("wired port: the address is gone, asking again"); }
            break;
        case R_BBA:
            if (foreign_dhcp) {
                bba_off(); dc_active = false;
                seen_macs = 0;
                up_on(); role = R_DETECT; t_role = t; hold_until = t + HOLD_US; cnt.ip[0] = 0;
                say("wired port: another DHCP server is on this cable, so it is a network, not a Dreamcast: back to uplink");
                break;
            }
            {
                bool now = t - last_dc_us < QUIET_US;
                if (now != dc_active) {
                    dc_active = now;
                    say(now ? "wired port: the Dreamcast's broadband adapter is sending"
                            : "wired port: the Dreamcast's broadband adapter has been quiet for 30 s");
                    dcnow_set_online(2, now);
                }
            }
            break;
        }
    }
}

bool wired_uplink_up(void) { return role == R_UPLINK; }

/* the page's experiment: the module's SPI clock 40 MHz instead of CONFIG_DCL_W5500_MHZ (the pins
   are the ESP32-S3's native SPI pins; short wires needed). Used from the next start. */
static bool w5_40;
bool wired_fast(void) { return w5_40; }
void wired_set_fast(bool on) {
    if (on == w5_40) return;
    w5_40 = on;
    nvs_handle_t h;
    if (nvs_open("dcl", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "w5_40", on); nvs_commit(h); nvs_close(h); }
    say(on ? "wired port: the W5500 module at 40 MHz after the next restart" : "wired port: the W5500 module at its normal clock after the next restart");
}

size_t wired_info_json(char *out, size_t cap) {
    return (size_t)snprintf(out, cap,
        "{\"present\":%s,\"kind\":\"%s\",\"link\":%s,\"role\":\"%s\",\"ip\":\"%s\",\"frames_in\":%lu,\"frames_out\":%lu,"
        "\"in_dropped\":%lu,\"out_dropped\":%lu,\"leases\":%lu,\"other_dhcp_seen\":%lu,\"fast\":%s,\"mhz\":%d}",
        present ? "true" : "false", eth ? "w5500" : via_usb ? "usb" : "none", link_on ? "true" : "false", role_name[role], cnt.ip,
        (unsigned long)cnt.rx, (unsigned long)cnt.tx, (unsigned long)cnt.rx_drop, (unsigned long)cnt.tx_drop,
        (unsigned long)cnt.leases, (unsigned long)cnt.foreign, w5_40 ? "true" : "false", w5_40 ? 40 : CONFIG_DCL_W5500_MHZ);
}

static esp_netif_t *make_netif(bool server, const uint8_t mac[6]) {
    static const esp_netif_ip_info_t ipi = {
        .ip      = { .addr = IPP_ESP(IPP_BOX) },
        .netmask = { .addr = IPP_ESP(IPP_MASK) },
        .gw      = { .addr = IPP_ESP(IPP_BOX) },
    };
    static esp_netif_driver_ifconfig_t drv[2];
    esp_netif_driver_ifconfig_t *d = &drv[server];
    d->transmit = tx_cb;
    d->driver_free_rx_buffer = free_cb;
    esp_netif_inherent_config_t base = { 0 };
    if (server) {
        base.flags = (esp_netif_flags_t)(ESP_NETIF_DHCP_SERVER | ESP_NETIF_FLAG_AUTOUP);
        base.ip_info = &ipi;
        base.if_key = "WIRED_BBA"; base.if_desc = "dcl_bba";
        base.route_prio = 4;                        /* never the way out */
    } else {
        base.flags = (esp_netif_flags_t)(ESP_NETIF_DHCP_CLIENT | ESP_NETIF_FLAG_GARP | ESP_NETIF_FLAG_EVENT_IP_MODIFIED);
        base.get_ip_event = IP_EVENT_ETH_GOT_IP;
        base.lost_ip_event = IP_EVENT_ETH_LOST_IP;
        base.if_key = "WIRED_UP"; base.if_desc = "dcl_wired";
        base.route_prio = 150;                      /* ahead of Wi-Fi (100) */
    }
    memcpy(base.mac, mac, 6);
    esp_netif_config_t cfg = { .base = &base, .driver = d, .stack = ESP_NETIF_NETSTACK_DEFAULT_ETH };
    esp_netif_t *n = esp_netif_new(&cfg);
    d->handle = n;                                  /* tx_cb tells the two apart by this */
    if (n) esp_netif_set_driver_config(n, d);
    return n;
}

void wired_start(void) {
    char m[160];
    {   nvs_handle_t h; uint8_t v = 0;
        if (nvs_open("dcl", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "w5_40", &v); nvs_close(h); }
        w5_40 = v; }
    spi_bus_config_t bus = {
        .miso_io_num = CONFIG_DCL_W5500_MISO, .mosi_io_num = CONFIG_DCL_W5500_MOSI,
        .sclk_io_num = CONFIG_DCL_W5500_SCLK, .quadwp_io_num = -1, .quadhd_io_num = -1,
    };
    if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) { say("wired port: the SPI bus could not be set up"); return; }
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
    uint8_t addr[6];
    dcside_mac(addr, 2);
    addr[0] |= 0x02;                                /* locally administered: not the cable network's address */
    addr[5] ^= 0x55;
    memcpy(own_mac, addr, 6); memcpy(w5_mac, addr, 6);
    if (!mac || !phy || esp_eth_driver_install(&ec, &eth) != ESP_OK) {
        if (mac) mac->del(mac);
        if (phy) phy->del(phy);
        spi_bus_free(SPI2_HOST);
        eth = NULL;
        int k = snprintf(m, sizeof m, "wired port: no W5500 module found (clock GPIO%d, MOSI %d, MISO %d, CS %d); a USB Ethernet adapter on the USB socket can be the port",
                         CONFIG_DCL_W5500_SCLK, CONFIG_DCL_W5500_MOSI, CONFIG_DCL_W5500_MISO, CONFIG_DCL_W5500_CS);
        log_add("esp32", m, (size_t)k);
    }
    if (eth) esp_eth_ioctl(eth, ETH_CMD_S_MAC_ADDR, addr);
    up_if = make_netif(false, addr);
    bba_if = make_netif(true, addr);
    if (!up_if || !bba_if) { say("wired port: no memory for the interfaces"); return; }
    if (eth) esp_eth_update_input_path(eth, eth_in, NULL);
    esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_eth, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_AP_STAIPASSIGNED, on_lease, NULL);
    present = eth != NULL;
    xTaskCreate(manager, "wired", 4096, NULL, 5, NULL);
    if (!eth) return;                               /* the USB adapter, when one comes (usbeth.c) */
    if (esp_eth_start(eth) != ESP_OK) { say("wired port: the W5500 did not start"); return; }
    int k = snprintf(m, sizeof m, "wired port: W5500 module found (%02x:%02x:%02x:%02x:%02x:%02x), waiting for a cable",
                     addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
    log_add("esp32", m, (size_t)k);
}
#else
bool wired_uplink_up(void) { return false; }
uint32_t wired_dc_ip(void) { return 0; }
struct netif *wired_dc_netif(void) { return NULL; }
size_t wired_info_json(char *out, size_t cap) { return (size_t)snprintf(out, cap, "{\"present\":false}"); }
void wired_start(void) { }
void wired_usb_attach(const uint8_t mac[6], bool on) { (void)mac; (void)on; }
void wired_usb_link(bool on) { (void)on; }
void wired_usb_frame(uint8_t *buf, uint32_t len) { (void)len; free(buf); }
bool wired_usb_wanted(void) { return false; }
#endif
