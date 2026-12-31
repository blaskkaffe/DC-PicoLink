/* DC-PicoLink ESP32 side: shared declarations */
#pragma once
#include "dnsredir_model.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* ---- link to the cable (link.c) ---- */
void link_start(void);
bool link_send(uint8_t ch, const void *p, size_t n);   /* false if the queue is full */
bool link_is_up(void);
const char *link_via(void);                          /* "usb", "spi" or "uart": how the cable is joined */
size_t link_room(void);                              /* free bytes in the queue to the cable */
size_t link_backlog(void);
struct netif;
void dcside_mac(uint8_t mac[6], int which);              /* dc_eth.c: this box's MAC on the cable's network (1) or the W5500 module (2) */
uint8_t *dcside_ports(void);                         /* dc_eth.c: the Dreamcast's TCP ports this session (ipfilter_model.h) */
void dcside_new_session(void);
void dcside_heard(struct netif *n);                  /* dc_eth.c: the Dreamcast was heard on this interface (Dreamcast network) */
#include "esp_netif.h"
void dcside_dhcp_pool(esp_netif_t *nif);
void dcside_nat_on(esp_netif_t *nif);                /* dc_eth.c: NAT out for one interface, the others untouched */             /* dc_eth.c: DHCP .2-.99 on a Dreamcast network interface */
void link_usb_set(bool on);                          /* usbport.c: a DC-PicoLink cable is on the USB port (or gone) */
void link_usb_rx(const uint8_t *p, size_t n);        /* usbport.c: bytes from that cable */
void link_tx_freed(void);                            /* usbport.c: a transfer took bytes to the cable */
bool usbport_start(char *why, size_t cap);           /* the USB host on this board's socket (modem builds) */
bool usbport_next_other(uint16_t *vid, uint16_t *pid, uint32_t wait_ms);   /* a device that is not a cable */
bool usbport_cable(void);                                /* a DC-PicoLink cable is on the USB port */
size_t usbport_bus_text(char *out, size_t cap);           /* "hub, cable, 0572:1324" */
bool cableflash_feed(const uint8_t *p, size_t n, bool first);   /* a .uf2 for the cable, as it is uploaded */
const char *cableflash_end(bool upload_ok);              /* ... done: restart the cable; text for the page */
uint32_t link_wire_baud(void);                       /* the Dreamcast serial line's rate, 0 = not known yet */                           /* bytes still waiting for the cable */
uint32_t link_port_baud(void);                       /* the serial port's set speed (115200 until the cable reports): CONNECT <baud> */
void ppp_serial_room(void);
int link_cable_mode(void);                           /* the cable's link.mode: 0 serial, 1 spi, 2 offline, -1 not reported */
bool link_ser_here(void);                            /* serial bytes from the Dreamcast come to this box (link.route) */
void ppp_cable_check(void);
uint32_t dnsd_cached(void);
bool ppp_exp_mss(void); bool ppp_exp_vj(void); void ppp_set_exp(bool mss, bool vj);   /* the page's PPP experiments */
bool wired_fast(void); void wired_set_fast(bool on);  /* the W5500 module at 40 MHz (next start) */                          /* DNS questions answered from the cache */                          /* ppp_srv.c, every second: end a serial call whose Dreamcast is gone */
void sdfs_from_cable(const uint8_t *p, size_t n);
const char *sdfs_save(const char *folder, const char *name, bool append,
                      size_t (*fill)(uint8_t *b, size_t cap, void *ctx), void *ctx, uint32_t *wrote_n, bool *more);   /* sdfs.c: a file from the box itself */
/* tracelog.c: the traffic log (every packet to and from the Dreamcast; page, pcapng, SD card) */
void tracelog_init(void);
void tracelog_start(void);
void tracelog_serial(bool modem, bool from_dc, const uint8_t *p, size_t n);
void tracelog_eth(bool bba, bool from_dc, const uint8_t *p, size_t n);
void tracelog_session_end(void);
int64_t dc_sd_seen_us(void);                           /* leds.c: when the Dreamcast last used the slot card (0 = not since the start) */
void tracelog_register(void *httpd_handle);
void dcprog_register(void *httpd_handle);              /* dcprog.c: newer dccheck programs for the Dreamcast, over the W5500 */
void cloudsave_register(void *httpd_handle);           /* cloudsave.c: save backups (in testing) */
void cloudsave_start(void);
/* cloudsave.c: files of the virtual SD card in the same flash store, by path (vcard.c); 0 = done */
bool vstore_open(char *why, size_t cap);
bool vstore_list(int i, char *path, size_t cap, uint32_t *size);
bool vstore_may_write(void);                            /* the Dreamcast is not online */
int vstore_put(const char *path, const uint8_t *d, uint32_t n, void (*idle)(void));   /* idle: called every now and then while it writes flash */
int vstore_del(const char *path, void (*idle)(void));
int vstore_hashes(const char *path, uint64_t *hh, uint32_t *nblk);
bool vstore_block(uint64_t h, uint8_t *out512);
/* vcard.c: the virtual SD card for openMenu's Serial VMU */
void vcard_start(void);
bool vcard_up(void);
size_t vcard_info_json(char *out, size_t cap);          /* for the session file: its state, no names of games */
void vcard_info(int *slots, char *title, size_t cap, int *slot);   /* its Serial VMU images; the game that runs ("" none) */
bool dc_is_off(void);                                   /* link.c: the cable says the Dreamcast is off */
void sdfs_start(void);                                  /* sdfs.c: looks at the card in the slot now and then */
size_t sdfs_info_json(char *out, size_t cap);           /* its saves, its free space; the game that runs */
bool testplan_armed(void);
bool testplan_running(void);                            /* dcprog.c */
bool vstore_usage(int *vmu, unsigned long *free_kb);    /* cloudsave.c: VMU saves backed up, room in the flash store */
bool sdfs_using(void);                                  /* sdfs.c: this board reads or holds the card in the slot now */
size_t store_info_json(char *out, size_t cap);          /* cloudsave.c: for the home card: flash, cloud, who uses the card */
void vcard_register(void *httpd_handle);
bool vcard_from_cable(const uint8_t *p, size_t n);      /* false: not for it */
bool vcard_put(const char *path, const uint8_t *d, uint32_t n);   /* a file from the cloud; false = not now */
bool vcard_unsaved(void);
int vstore_cloud(const char *path);                     /* -1 not a file for the cloud, 0 not there yet, 1 it is */
bool vcard_in_use(void);                                /* the Dreamcast used it in the last seconds */
void cablefw_size_hint(size_t uf2_bytes);             /* cablefw.c: the .uf2's size, before its first piece */
void dial_note(const char *number);                  /* ppp_srv.c: a word about a number some games refuse */
/* cablefw.c: the cable's firmware over the link (any link, no USB or BOOTSEL); the cable must say fwup */
bool cablefw_link_ok(void);
bool cablefw_feed(const uint8_t *p, size_t n, bool first);
const char *cablefw_end(bool upload_ok);
void cablefw_from_cable(const uint8_t *p, size_t n);
/* update.c: online update from GitHub (releases or test builds), both boards */
void update_init(void);
bool update_busy(void);
void update_post(const char *body);
size_t update_info_json(char *out, size_t cap);
/* https.c: the page on https:// too (the box's own certificate) */
#include "esp_http_server.h"
void https_start(int handlers, void (*register_all)(httpd_handle_t));   /* LINK_CH_SD answers (sdfs.c) */                          /* from the link: the cable took bytes (serial queue, ppp_srv.c) */
void link_wait_room(int ms);                         /* until the cable takes bytes, at most ms (not from the link task) */

typedef struct {
    uint32_t good, crc_bad, broken, lost;     /* from the cable */
    uint32_t sent, send_full;                 /* to the cable */
    uint32_t ser_in, ser_out, eth_in;         /* bytes / frames */
    uint32_t test_echo;                       /* self-test packets sent back to the cable */
} link_stats_t;
void link_get_stats(link_stats_t *s);

void link_note_ser_out(size_t n);                     /* bytes sent to the DC (counter) */

/* What the cable said in its last answer to "get hello" / "get link.*" (text, one key per line) */
bool link_eth_is_computer(void);                       /* cable says: network frames are from a computer on its USB */
size_t link_cable_info(char *out, size_t cap);
/* Send a dc1 message to the cable; the answer appears in link_last_answer() */
bool link_dc1(const char *msg, size_t n);
size_t link_last_answer(char *out, size_t cap, uint32_t *seq);

/* ---- logs kept for the web page (main.c) ---- */
/* status lines from the cable and the ESP32's own notes; each has a running number */
char *gz_open(const uint8_t *gz, size_t n, size_t *len);   /* gz.c: a built-in gzip file, unpacked in PSRAM (free it); NULL: no room */
void *ext_alloc(size_t n);                                /* main.c: zeroed memory in PSRAM (buffers that need no speed); NULL when it has no room */
bool task_ext(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *h);   /* main.c: stack in PSRAM: never for a task that touches the flash */
const char *uplink_kind(void);                          /* speedtest.c: this board's way out: "wifi", "eth" or "" */
void speedtest_register(void *h);                         /* speedtest.c: the box's own Internet speed (/api/speedtest) */
bool tcp_ok_here(const char *who);                       /* main.c: false (and a status line) in a PSRAM-stack task: no TCP connect there */
void task_ext_end(void);                                  /* main.c: a task_ext task ends itself */
void log_add(const char *src, const char *text, size_t n);
void session_put(const char *t, size_t n);              /* main.c: text into the testing session's file */
size_t session_read(uint32_t off, char *out, size_t cap, uint32_t *left);
void session_clear(void);
void burst_start(void);                                 /* burst.c: dccheck's line test, UDP 32771 */
esp_err_t web_async(httpd_req_t *r, esp_err_t (*fn)(httpd_req_t *));   /* web.c: a slow answer from a worker, not the server's task */
esp_err_t web_reg(httpd_handle_t h, const httpd_uri_t *u);  /* web.c: register a handler (closes after the answer when asked) */
bool web_from_dc(httpd_req_t *r);                       /* web.c: the request comes from the Dreamcast */
void session_register(void *httpd_handle);               /* session.c: GET /api/session.txt, POST /api/session (clear) */
void say_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   /* a status line */
#include "esp_http_client.h"
int https_req(const char *url, http_event_handle_cb ev, int timeout_ms, const char *ua, const char *post, esp_err_t *er);
size_t log_since(uint32_t since, char *json_out, size_t cap, uint32_t *next);
/* serial bytes seen in both directions, for the monitor */
void ser_mon_add(bool from_dc, const uint8_t *p, size_t n);
void ser_mon_enable(bool on);                            /* the page's serial monitor switch (off at start) */
bool ser_mon_on(void);
bool ser_mon_keep(void);                               /* the monitor stays on after a restart */
void ser_mon_set_keep(bool on);
size_t ser_mon_since(uint32_t since, char *json_out, size_t cap, uint32_t *next);

/* ---- Internet for the Dreamcast over the serial cable (E-3) ---- */
/* ppp_srv.c: the Hayes modem stub and the PPP server on the serial channel */
void ppp_srv_start(void);
void ser_from_dc(const uint8_t *p, size_t n);          /* serial bytes from the Dreamcast */
void ppp_srv_set_enabled(bool on);                      /* off: serial bytes only go to the monitor */
size_t net_info_json(char *out, size_t cap);            /* one JSON object for the web page */
/* dcnet.c: a call passed to DCNet (flyinghead's access points) instead of our PPP server */
typedef size_t (*dcnet_out_t)(const void *data, size_t len);
typedef void (*dcnet_done_t)(void);
void dcnet_start(void);
int dcnet_mode(void);                                   /* DCNET_OFF / _PREFIX (*69) / _ALWAYS */
void dcnet_set_mode(int m);
bool dcnet_selected(void);                              /* the network switch: true = DCNet for every call and every program on Ethernet, false = DCNow! (this box) */
bool dcnet_star69(void);                                /* with DCNow! selected, *69 before the number still goes to DCNet */
void dcnet_select(bool dcnet, const char *who);         /* who: "page", "DC API", "openMenu" (for the status line) */
void dcnet_set_star69(bool on);
bool dc_session_busy(void);                             /* a call or a Dreamcast network session is going on */
bool dcnet_call(const char *number, dcnet_out_t out, dcnet_done_t done);
void dcnet_from_dc(const uint8_t *p, size_t n);
void dcnet_hangup(void);
bool dcnet_active(void);
/* a Dreamcast on Ethernet: iface 1 = the cable's W5500 (dc_eth.c), 2 = the wired port's Broadband Adapter (wired.c) */
typedef bool (*dcnet_eth_out_t)(const uint8_t *f, size_t n);   /* a frame from DCNet to the Dreamcast; false = no room now, try again */
void dcnet_eth_port(int iface, dcnet_eth_out_t out);
bool dcnet_eth_frame(int iface, const uint8_t *f, size_t n, const uint8_t mac[6]);   /* a frame from it; mac: this box's there. true = DCNet's */
void dcnet_eth_gone(int iface);                         /* its cable was unplugged */
bool dcnet_eth_on(int iface);                           /* the program there is on DCNet */
uint32_t dcnet_eth_ip(void);                            /* its address from DCNet (network order), 0 = none */
void dcnet_try(unsigned seconds);                       /* DCNet for so long without changing the setting (dccheck); 0 = over */
size_t dcnet_info_json(char *out, size_t cap);
bool ppp_srv_up(void);                                  /* a PPP call is up */
/* a call through the USB modem uses the same PPP server */
bool ppp_modem_call_start(bool capcom);
void ppp_modem_bytes(const uint8_t *p, size_t n);
void ppp_modem_call_end(void);
/* usbmodem.c: a USB voice modem on this board's USB socket (the Dreamcast's own modem calls it) */
void usbmodem_start(void);
size_t usbmodem_write(const void *data, size_t len);
void usbmodem_call_over(void);                          /* PPP ended: hang up */
size_t usbmodem_info_json(char *out, size_t cap);
/* the modem, for netlink.c (from the modem task only) */
bool um_cmd(const char *c, int ms);
bool um_connect(bool originate, int ms);                /* ATA / ATX1D, then the data goes to um_read */
int  um_read(uint8_t *b, size_t cap, int ms);           /* 0 = nothing yet, -1 = the call is over */
bool um_carrier(void);
bool um_gone(void);
void um_hangup(void);
void um_stop_tone(void);
/* netlink.c: Netlink tunnel (direct dial, game servers, XBAND), as DreamPi's netlink.py */
struct nl_servers_s;
void netlink_start(void);
const void *netlink_servers_raw(void);
#define netlink_servers() ((const nl_servers_t *)netlink_servers_raw())
const char *netlink_mode_name(int mode);
void netlink_run(const void *dial);                     /* a nl_dial_t from nl_classify */
bool netlink_idle_poll(void);                           /* during the dial tone: true if it handled a call */
size_t netlink_info_json(char *out, size_t cap);
/* dc_eth.c: the cable's W5500 network as a second interface (E-4) */
void dc_eth_start(void);
void eth_from_dc(const uint8_t *p, size_t n);          /* one Ethernet frame from the Dreamcast */
size_t eth_info_json(char *out, size_t cap);
/* dnsd.c: the small DNS server for the Dreamcast */
/* one secure (HTTPS) connection at a time: each needs about 30 KB while it runs */
void tls_lock(void);
void tls_unlock(void);
void dnsd_start(void);
int dns_tcp_ask(uint32_t server_host_order, const uint8_t *q, size_t qn, uint8_t *a, size_t cap, int ms);
void dnsd_use_tcp(bool on);                             /* the router fakes UDP DNS answers: forward over TCP */
bool dnsd_tcp(void);
void dnsd_set_listen(int which, bool on, uint32_t ip_host_order);   /* 0 = PPP call, 1 = Ethernet side, 2 = wired port (BBA) */
dnr_t *dnsd_redirect_table(void);                         /* dnsd.c: the DNS rule's table, for the packet filters */
bool dnsd_redirect_on(void);
void dnsd_set_redirect(bool on);
void dnsd_redirect_counts(uint32_t *redirected, uint32_t *answered);
void dnsd_info(uint32_t *q, uint32_t *fwd, uint32_t *ovr, uint32_t *nx, int *n_ovr, int *n_up, char *last, size_t cap);
/* dcnow.c: DCNow! reports */
void dcnow_start(void);
void dcnow_note_domain(const char *domain);
void dcnow_set_online(int source, bool on);                /* 0 = PPP call, 1 = Ethernet side, 2 = wired port (BBA), 3 = Netlink game server; reports while any is on */
void dcnow_set_enabled(bool on);
bool dcnow_enabled(void);
void dcnow_info(uint32_t *ok, uint32_t *fail);
size_t dcnow_id_json(char *o, size_t cap);                 /* {"own"}: the first 12 characters of this box's DCNow! ID */

/* ---- VPN to Dreamcast Live (vpn.c, E-7) ---- */
void vpn_start(void);
void vpn_set_enabled(bool on);
void vpn_auto_on(const char *why);
int vpn_profiles_n(void);
uint32_t vpn_dc_addr(void);                             /* the Dreamcast's address in the VPN (host order), 0 = no tunnel */
uint32_t ppp_dc_ip(void);                               /* network order, 0 = no PPP call */
uint32_t dc_eth_dc_ip(void);
uint32_t dc_eth_tx_drops(void);
uint32_t ppp_queue_drops(void);   /* ppp_srv.c: packets to the Dreamcast dropped in the box (serial queue full) */
void testplan_done(const char *result);               /* dcprog.c: the automatic test run's summary arrived */                     /* frames to the W5500 cable dropped here (the link to it full) */
bool dc_eth_recent(int64_t us);                         /* a frame from the Dreamcast over the cable in the last us */
bool dc_eth_is_active(void);                           /* the Dreamcast is using the cable's network right now */
uint32_t wired_dc_ip(void);
struct netif;
struct netif *ppp_dc_netif(void);                        /* the PPP call's interface */
bool ppp_dc_lanmode(void);                               /* this call gives the Dreamcast its home address (dclan.c) */
struct netif *dc_eth_netif(void);
struct netif *wired_dc_netif(void);
void leds_start(void);                                   /* leds.c: the RGB LED (leds_model.h) */
extern volatile uint32_t leds_dc_data;
void leds_update_mark(void);                              /* leds.c: a firmware upload is running (white slow blink) */
void leds_from_cable(const uint8_t *p, size_t n);         /* leds.c: LINK_CH_LED from the cable (its SD activity) */                    /* bumped wherever the Dreamcast's data passes (the LED's blinks) */
int ppp_led_way(bool *setting_up);                        /* ppp_srv.c: 0 no call, 1 serial cable, 2 USB modem */
uint32_t ppp_frames_in(void);                             /* ppp_srv.c: PPP frames from the Dreamcast */
bool wired_dc_active(void);                               /* wired.c: a Dreamcast on the BBA socket, heard in the last 30 s */
bool wired_dc_recent(int64_t us);                         /* ... in the last us */
void dcside_trace(bool from_dc, const uint8_t *f, size_t n);   /* dc_eth.c: a session's first Ethernet frames in the log */
void dcside_trace_new(void);
void dcfix_tick(void);                                   /* dcfix.c: proxy ARP and direct delivery for a Dreamcast with a fixed address of any network */
void dcfix_counts(uint32_t *answered, uint32_t *learnt);
bool dcside_is_dc(uint32_t host_order);                  /* dc_eth.c: an address a connected Dreamcast has (192.168.98.x or its fixed one) */
void dpbba_start(void);                                  /* dpbba.c: answers DreamPi BBA Link's "DPBBA?" (UDP 9998) on the Dreamcast side */
uint32_t dpbba_asked(void);
struct netif *vpn_netif(void);                           /* the tunnel, NULL when down */
/* dclan.c: the Dreamcast's own address on the home network, as on a DreamPi */
void dclan_start(void);
bool dclan_addrs(uint32_t *this_ip, uint32_t *dc_ip);    /* host order; false = none (NAT as before) */
uint32_t dclan_dc_ip(void);
bool dclan_decided(void);                               /* the home-address pick is done (either way) */                              /* host order, 0 = none */
size_t dclan_info_json(char *o, size_t cap);
void dclan_as_home(uint16_t port, uint32_t peer_n);      /* next TCP connection from local port `port` to peer goes out as the home address */
void dclan_as_home_end(void);
const void *dnat_rules(void);                         /* dnat.c: the address swaps now in force (an ipf_dnat_t *), or NULL */
void dnat_fetch_poll(void);                             /* dnat.c: DreamPi's dnat.txt address swaps, run from dcnow.c's task */
void dnsd_fetch_poll(void);                              /* dnsd.c: the DNS list download, run from dcnow.c's task */
/* portfwd.c: game ports to the Dreamcast (NAT port maps) and from the router (UPnP), as DreamPi */
void portfwd_start(void);
void portfwd_set_enabled(bool on);
size_t portfwd_info_json(char *out, size_t cap);
bool vpn_enabled(void);
bool vpn_all(void);                                     /* everything from the Dreamcast through the tunnel (page switch) */
void vpn_set_all(bool on);
void vpn_set_pick(const char *host);                    /* "auto" or a server from the profiles */
size_t vpn_info_json(char *out, size_t cap);

/* ---- Wi-Fi (wifi.c) ---- */
bool wifi_sta_up(void);

/* pubip.c: our public Internet address (0 = not known yet) */
uint32_t pubip_get(void);
void dcnow_own_id(char *id65);
const char *wifi_sta_ssid(void);
const char *wifi_ap_name(void);
bool privacy_on(void);                                /* session.c: personal data out of shared logs (on by default) */
void pubip_hint(uint32_t host_order);                  /* the router's public outside address (UPnP), a fallback */
void pubip_start(void);
void wifi_start(void);
#define DCL_AP_IP "192.168.4.1"                          /* the setup network's address, and the page on it (ipplan_model.h) */
void wifi_set_sta(const char *ssid, const char *pass);
size_t wifi_info_json(char *out, size_t cap);
size_t wifi_scan_json(char *out, size_t cap);          /* the list of networks in range, for the page (takes a few seconds) */
int wifi_scan(bool force);                              /* runs a scan: number found, -1 refused (a Dreamcast session; force skips that), -2 did not run */
int wifi_scan_count(void);                              /* results of the last scan, -1 = none yet */
bool wifi_scan_get(int i, int *rssi, int *open, char *ssid, size_t cap);
const char *wifi_state_text(void);                      /* none | connecting | connected | failed */
const char *wifi_error_text(void);                      /* why it failed, "" when it did not */
const char *wifi_saved_ssid(void);
const char *wifi_ip_text(void);

/* ---- the wired Ethernet port: a real W5500 module on the ESP32's SPI pins (wired.c) ---- */
void wired_start(void);
bool wired_uplink_up(void);                             /* a router answered: the wired network is the way out */
size_t wired_info_json(char *out, size_t cap);
/* is there a way to the Internet (Wi-Fi joined, or the wired uplink) */
static inline bool inet_up(void) { return wifi_sta_up() || wired_uplink_up(); }

/* ---- web page (web.c) ---- */
void web_start(void);

/* JSON string escaping into out; returns bytes written (no terminator counted) */
size_t json_escape(char *out, size_t cap, const char *s, size_t n);
