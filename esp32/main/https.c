/*
 * The page on https:// too (port 443), for browsers that insist on it. The certificate is made by
 * the box itself the first time (an EC P-256 key, valid to 2049, for dc-picolink.local,
 * 192.168.4.1 and the box's names) and kept in NVS ("https"), so it stays the same over restarts
 * and updates: the browser warns once ("not private": nobody vouches for a box on your own
 * network), then remembers. http:// stays as it was.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_https_server.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"
#include "nvs.h"
#include "mbedtls/pk.h"
#include "mbedtls/ecp.h"
#include "mbedtls/x509_crt.h"
#include "app.h"

#define PEM_MAX 1600

static int rng(void *ctx, unsigned char *b, size_t n) { (void)ctx; esp_fill_random(b, n); return 0; }

/* a new key and self-signed certificate, as PEM; true = made */
static bool make_cert(char *crt, char *key) {
    mbedtls_pk_context pk; mbedtls_x509write_cert w;
    mbedtls_pk_init(&pk); mbedtls_x509write_crt_init(&w);
    bool ok = false;
    unsigned char serial[8]; esp_fill_random(serial, sizeof serial); serial[0] &= 0x7F;
    static const uint8_t ip_ap[4] = { 192, 168, 4, 1 };
    mbedtls_x509_san_list ip = { .node = { .type = MBEDTLS_X509_SAN_IP_ADDRESS,
                                           .san.unstructured_name = { .tag = 0, .len = 4, .p = (unsigned char *)ip_ap } }, .next = NULL };
    static const char n1[] = "dc-picolink.local", n2[] = "dreampi.local";
    mbedtls_x509_san_list d2 = { .node = { .type = MBEDTLS_X509_SAN_DNS_NAME,
                                           .san.unstructured_name = { .len = sizeof n2 - 1, .p = (unsigned char *)n2 } }, .next = &ip };
    mbedtls_x509_san_list d1 = { .node = { .type = MBEDTLS_X509_SAN_DNS_NAME,
                                           .san.unstructured_name = { .len = sizeof n1 - 1, .p = (unsigned char *)n1 } }, .next = &d2 };
    if (mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) == 0 &&
        mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(pk), rng, NULL) == 0) {
        mbedtls_x509write_crt_set_version(&w, MBEDTLS_X509_CRT_VERSION_3);
        mbedtls_x509write_crt_set_md_alg(&w, MBEDTLS_MD_SHA256);
        mbedtls_x509write_crt_set_subject_key(&w, &pk);
        mbedtls_x509write_crt_set_issuer_key(&w, &pk);
        if (mbedtls_x509write_crt_set_subject_name(&w, "CN=DC-PicoLink,O=DC-PicoLink") == 0 &&
            mbedtls_x509write_crt_set_issuer_name(&w, "CN=DC-PicoLink,O=DC-PicoLink") == 0 &&
            mbedtls_x509write_crt_set_serial_raw(&w, serial, sizeof serial) == 0 &&
            mbedtls_x509write_crt_set_validity(&w, "20240101000000", "20491231235959") == 0 &&
            mbedtls_x509write_crt_set_basic_constraints(&w, 0, -1) == 0) {
            mbedtls_x509write_crt_set_subject_alternative_name(&w, &d1);     /* names: nice to have */
            ok = mbedtls_x509write_crt_pem(&w, (unsigned char *)crt, PEM_MAX, rng, NULL) == 0 &&
                 mbedtls_pk_write_key_pem(&pk, (unsigned char *)key, PEM_MAX) == 0;
        }
    }
    mbedtls_x509write_crt_free(&w); mbedtls_pk_free(&pk);
    return ok;
}

static int hs_n;
static void (*hs_reg)(httpd_handle_t);
static void https_task(void *a);
/* in its own task: making the key and certificate needs about 8 KB of stack, more than the
   start-up task has (that overflowed: a crash at every start, and the update went back) */
void https_start(int handlers, void (*register_all)(httpd_handle_t)) {
    hs_n = handlers; hs_reg = register_all;
    if (xTaskCreate(https_task, "https_start", 12288, NULL, 3, NULL) != pdPASS) say_line("https: no memory to start; the page stays on http:// only");
}

static void https_go(void) {
    int handlers = hs_n; void (*register_all)(httpd_handle_t) = hs_reg;
    char *crt = ext_alloc(PEM_MAX), *key = ext_alloc(PEM_MAX);
    if (!crt || !key) { free(crt); free(key); say_line("https: no memory; the page stays on http:// only"); return; }
    nvs_handle_t h;
    size_t cn = PEM_MAX, kn = PEM_MAX;
    bool have = nvs_open("https", NVS_READONLY, &h) == ESP_OK && nvs_get_str(h, "crt", crt, &cn) == ESP_OK && nvs_get_str(h, "key", key, &kn) == ESP_OK;
    if (have) nvs_close(h);
    if (!have) {
        if (!make_cert(crt, key)) { say_line("https: could not make a certificate; the page stays on http:// only"); free(crt); free(key); return; }
        if (nvs_open("https", NVS_READWRITE, &h) == ESP_OK) { nvs_set_str(h, "crt", crt); nvs_set_str(h, "key", key); nvs_commit(h); nvs_close(h); }
        say_line("https: made this box's own certificate (browsers warn once: nobody vouches for a box on your network)");
    }
    httpd_ssl_config_t c = HTTPD_SSL_CONFIG_DEFAULT();
    c.httpd.max_open_sockets = 2;
    c.httpd.ctrl_port = 32770;               /* its default (32769) is the DCNow! server's (dcnow.c): the bind failed, ESP_FAIL */
    c.httpd.lru_purge_enable = true;
    c.httpd.max_uri_handlers = (uint16_t)handlers;
    c.servercert = (const uint8_t *)crt; c.servercert_len = strlen(crt) + 1;
    c.prvtkey_pem = (const uint8_t *)key; c.prvtkey_len = strlen(key) + 1;
    httpd_handle_t s = NULL;
    esp_err_t e = httpd_ssl_start(&s, &c);
    if (e != ESP_OK) {
        say_line("https: the server did not start (%s; internal memory free %u KB, largest block %u KB, sockets %d); the page stays on http://",
                 esp_err_to_name(e), (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >> 10),
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) >> 10), CONFIG_LWIP_MAX_SOCKETS);
        return;
    }   /* crt/key stay: the server keeps pointers */
    register_all(s);
    say_line("https: the page is also on https:// (port 443)");
}

static void https_task(void *a) { (void)a; https_go(); vTaskDelete(NULL); }
