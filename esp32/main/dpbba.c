/*
 * DreamPi BBA Link's question (rules: ../../firmware/dpbba_model.h). Games patched by DC99 for
 * the broadband adapter ask "DPBBA?" on UDP 9998 whether a DreamPi is in their path; with the
 * answer they go through it and the Dreamcast Live VPN (Power Smash, Sega Tetris), without it
 * they keep their normal connection. This box already is what the DreamPi is for them (gateway,
 * DNS, the VPN at tun+1, DCNow!), so it answers on the BBA port and the cable's W5500.
 */
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/udp.h"
#include "lwip/ip.h"
#include "lwip/tcpip.h"
#include "lwip/priv/tcpip_priv.h"
#include "dpbba_model.h"
#include "app.h"

static const char *TAG = "dpbba";
static struct udp_pcb *pcb;
static uint32_t asked, last_ip;
static int64_t said_us;

static void on_recv(void *arg, struct udp_pcb *u, struct pbuf *p, const ip_addr_t *addr, u16_t port) {
    (void)arg; (void)port;
    struct netif *in = ip_current_input_netif();
    bool dc = in && (in == wired_dc_netif() || in == dc_eth_netif());
    uint8_t d[6] = { 0 };
    u16_t n = pbuf_copy_partial(p, d, sizeof d, 0);
    uint32_t src = addr && IP_IS_V4(addr) ? lwip_ntohl(ip4_addr_get_u32(ip_2_ip4(addr))) : 0;
    pbuf_free(p);
    if (!dpbba_answer(d, n, dc, src)) return;
    struct pbuf *a = pbuf_alloc(PBUF_TRANSPORT, DPBBA_ANSWER_LEN, PBUF_RAM);
    if (!a) return;
    memcpy(a->payload, DPBBA_ANSWER, DPBBA_ANSWER_LEN);
    udp_sendto_if(u, a, addr, DPBBA_PORT, in);          /* out the cable it came in on, from this box's address there */
    pbuf_free(a);
    asked++;
    int64_t t = esp_timer_get_time();
    if (src != last_ip || t - said_us > 60LL * 1000000) {
        last_ip = src; said_us = t;
        say_line("BBA: a patched game asked for the DreamPi: answered %u.%u.%u.%u (its traffic goes the DreamPi way: this box, the VPN, DCNow!)",
                 (unsigned)(src >> 24), (unsigned)(src >> 16 & 255), (unsigned)(src >> 8 & 255), (unsigned)(src & 255));
    }
}

static err_t open_cb(struct tcpip_api_call_data *c) {
    (void)c;
    pcb = udp_new();
    if (!pcb) return ERR_MEM;
    ip_set_option(pcb, SOF_BROADCAST);
    if (udp_bind(pcb, IP_ADDR_ANY, DPBBA_PORT) != ERR_OK) { udp_remove(pcb); pcb = NULL; return ERR_USE; }
    udp_recv(pcb, on_recv, NULL);
    return ERR_OK;
}

void dpbba_start(void) {
    struct tcpip_api_call_data c;
    if (tcpip_api_call(open_cb, &c) != ERR_OK) ESP_LOGW(TAG, "could not listen on UDP %d", DPBBA_PORT);
}

uint32_t dpbba_asked(void) { return asked; }
