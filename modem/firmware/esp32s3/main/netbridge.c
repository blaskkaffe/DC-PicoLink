#include "netbridge.h"
#include <string.h>
#include "esp_log.h"
#include "lwip/tcpip.h"
#include "lwip/dns.h"
#include "lwip/ip4_addr.h"
#include "lwip/lwip_napt.h"
#include "netif/ppp/pppapi.h"
#include "netif/ppp/pppos.h"

static const char *TAG = "netbridge";

static nb_config_t cfg;
static ppp_pcb *ppp;
static struct netif ppp_netif;
static volatile bool up, active;
static ip4_addr_t our_ip, his_ip;

static u32_t ppp_output(ppp_pcb *pcb, u8_t *data, u32_t len, void *ctx)   /* lwIP 2.1 in ESP-IDF 5.3 */
{
    (void)pcb; (void)ctx;
    cfg.send(cfg.user, (const uint8_t *)data, len);
    return len;
}

static void napt_on(void *arg)
{
    (void)arg;
    ip_napt_enable(ip4_addr_get_u32(&our_ip), 1);
}

static void ppp_status(ppp_pcb *pcb, int err, void *ctx)
{
    (void)pcb; (void)ctx;
    if (err == PPPERR_NONE) {
        up = true;
        ESP_LOGI(TAG, "PPP up: Dreamcast is %s", ip4addr_ntoa(netif_ip4_gw(&ppp_netif)));
        tcpip_callback(napt_on, NULL);
    } else {
        up = false;
        ESP_LOGI(TAG, "PPP down (err %d)", err);
    }
}

/* Runs in the tcpip thread: PPP settings are not thread-safe. */
static void setup_in_tcpip(void *arg)
{
    (void)arg;
    ip4_addr_t dns;
    ip4addr_aton(cfg.local_ip, &our_ip);
    ip4addr_aton(cfg.remote_ip, &his_ip);
    if (cfg.dns && cfg.dns[0]) {
        ip4addr_aton(cfg.dns, &dns);
    } else {
        const ip_addr_t *up_dns = dns_getserver(0);
        ip4_addr_copy(dns, *ip_2_ip4(up_dns));
    }
    ppp_set_ipcp_ouraddr(ppp, &our_ip);
    ppp_set_ipcp_hisaddr(ppp, &his_ip);
    ppp_set_ipcp_dnsaddr(ppp, 0, &dns);
    if (cfg.dns2 && cfg.dns2[0]) {
        ip4_addr_t dns2;
        ip4addr_aton(cfg.dns2, &dns2);
        ppp_set_ipcp_dnsaddr(ppp, 1, &dns2);
    }
    if (cfg.pap_user) {
        /* DreamPi requires PAP but accepts any login; lwIP checks one fixed pair */
        ppp_set_auth(ppp, PPPAUTHTYPE_PAP, cfg.pap_user, cfg.pap_password ? cfg.pap_password : "");
        ppp_set_auth_required(ppp, 1);
    } else {
        ppp_set_auth(ppp, PPPAUTHTYPE_ANY, "", "");
        ppp_set_auth_required(ppp, 0);   /* standard clients then skip authentication */
    }
    ppp_set_silent(ppp, 1);                        /* wait for the Dreamcast's LCP */
    ESP_LOGI(TAG, "PPP server %s -> %s, DNS %s", cfg.local_ip, cfg.remote_ip, ip4addr_ntoa(&dns));
}

void nb_init(const nb_config_t *c)
{
    cfg = *c;
    ppp = pppapi_pppos_create(&ppp_netif, ppp_output, ppp_status, NULL);
    if (!ppp) ESP_LOGE(TAG, "pppos_create failed");
}

void nb_call_connected(void)
{
    if (!ppp || active) return;
    tcpip_callback(setup_in_tcpip, NULL);  /* refresh DNS each call (Wi-Fi may have changed) */
    active = true;
    pppapi_listen(ppp);
}

void nb_call_ended(void)
{
    if (!ppp || !active) return;
    active = false;
    up = false;
    pppapi_close(ppp, 1);                  /* nocarrier = 1: no LCP terminate exchange */
}

void nb_input(const uint8_t *p, size_t n)
{
    if (ppp && active) pppos_input_tcpip(ppp, (u8_t *)p, (int)n);
}

bool nb_ppp_up(void) { return up; }
