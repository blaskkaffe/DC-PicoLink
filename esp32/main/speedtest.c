/*
 * The box's own Internet speed (2026-12-13), over whatever carries it now (Wi-Fi, the W5500 module
 * or a USB Ethernet adapter as the uplink): download and upload against Cloudflare's speed test
 * (speed.cloudflare.com, HTTPS) and the time a small request takes. The Dreamcast's own link
 * (serial, W5500 cable, modem, BBA) is measured by dccheck against burst.c; this is the other half
 * of the way to a game server.
 *
 *   GET /api/speedtest          the last result (one line of text)
 *   GET /api/speedtest?run=1    measures now (about 15 s) and answers with the new line
 *
 * The measuring runs in a task with an internal stack (it opens TCP connections: see
 * tcp_ok_here); the request waits on the web worker (web_async), so the page keeps answering.
 */
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "app.h"

#define ST_DOWN_BYTES 4000000u                 /* 4 MB: a few seconds on a home line, not minutes */
#define ST_UP_BYTES   1000000u
#define ST_HOST "https://speed.cloudflare.com"

static char last[200] = "no speed test yet";
static SemaphoreHandle_t lk, done;
static struct { int64_t t0, t_first, t_last; size_t n; } dn;

static esp_err_t down_ev(esp_http_client_event_t *e) {
    if (e->event_id != HTTP_EVENT_ON_DATA || esp_http_client_get_status_code(e->client) != 200) return ESP_OK;
    int64_t t = esp_timer_get_time();
    if (!dn.n) dn.t_first = t;
    dn.n += (size_t)e->data_len; dn.t_last = t;
    return ESP_OK;
}

/* the uplink in use, as the page names it */
static const char *uplink_name(void) {
    esp_netif_t *n = esp_netif_get_default_netif();
    const char *k = n ? esp_netif_get_ifkey(n) : NULL;
    if (!k) return "no uplink";
    if (!strncmp(k, "WIFI_STA", 8)) return "Wi-Fi";
    if (!strcmp(k, "WIRED_UP")) return "the W5500 module";
    if (!strcmp(k, "USB_UP")) return "the USB Ethernet adapter";
    return k;
}

const char *uplink_kind(void) {
    esp_netif_t *n = esp_netif_get_default_netif();
    const char *k = n ? esp_netif_get_ifkey(n) : NULL;
    return !k ? "" : !strncmp(k, "WIFI_STA", 8) ? "wifi" : !strcmp(k, "WIRED_UP") || !strcmp(k, "USB_UP") ? "eth" : "";
}

/* upload: one POST of ST_UP_BYTES, written in pieces (no buffer that big) */
static int up_test(uint32_t *ms) {
    esp_http_client_config_t c = { .url = ST_HOST "/__up", .method = HTTP_METHOD_POST, .timeout_ms = 20000,
                                   .crt_bundle_attach = esp_crt_bundle_attach, .buffer_size = 1024 };
    esp_http_client_handle_t h = esp_http_client_init(&c);
    if (!h) return -1;
    esp_http_client_set_header(h, "Content-Type", "application/octet-stream");
    int code = -1;
    static char piece[2048];
    memset(piece, 'x', sizeof piece);
    int64_t t0 = esp_timer_get_time();
    if (esp_http_client_open(h, (int)ST_UP_BYTES) == ESP_OK) {
        size_t left = ST_UP_BYTES;
        while (left) {
            int k = esp_http_client_write(h, piece, left < sizeof piece ? (int)left : (int)sizeof piece);
            if (k <= 0) break;
            left -= (size_t)k;
        }
        if (!left && esp_http_client_fetch_headers(h) >= 0) code = esp_http_client_get_status_code(h);
    }
    *ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
    return code;
}

static void run_task(void *a) {
    (void)a;
    char t[200];
    const char *via = uplink_name();
    if (!tcp_ok_here("speed test")) { snprintf(last, sizeof last, "speed test: could not run"); xSemaphoreGive(done); vTaskDelete(NULL); return; }
    /* latency: a tiny request, twice (the first opens DNS and TLS caches) */
    int64_t t0 = esp_timer_get_time();
    memset(&dn, 0, sizeof dn);
    int c0 = https_req(ST_HOST "/__down?bytes=0", down_ev, 8000, "DC-PicoLink", NULL, NULL);
    t0 = esp_timer_get_time();
    c0 = https_req(ST_HOST "/__down?bytes=0", down_ev, 8000, "DC-PicoLink", NULL, NULL);
    uint32_t req_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    /* download */
    memset(&dn, 0, sizeof dn);
    dn.t0 = esp_timer_get_time();
    char url[96]; snprintf(url, sizeof url, ST_HOST "/__down?bytes=%u", ST_DOWN_BYTES);
    int cd = https_req(url, down_ev, 30000, "DC-PicoLink", NULL, NULL);
    double ds = dn.t_last > dn.t_first ? (double)(dn.t_last - dn.t_first) / 1e6 : 0;
    double down = ds > 0 ? (double)dn.n * 8 / ds / 1e6 : 0;
    /* upload (under the TLS lock: one secure connection at a time, as https_req) */
    uint32_t ums = 0;
    tls_lock();
    int cu = up_test(&ums);
    tls_unlock();
    double up = cu == 200 && ums ? (double)ST_UP_BYTES * 8 / ((double)ums / 1000) / 1e6 : 0;
    if (cd != 200 || dn.n < ST_DOWN_BYTES / 2)
        snprintf(t, sizeof t, "speed test (%s): download failed (HTTP %d, %u KB)%s", via, cd, (unsigned)(dn.n / 1024),
                 c0 == 200 ? "" : "; Cloudflare's speed test did not answer");
    else {
        char us[24];
        if (cu == 200) snprintf(us, sizeof us, "%.1f Mbit/s", up); else snprintf(us, sizeof us, "failed (HTTP %d)", cu);
        snprintf(t, sizeof t, "speed test (%s): down %.1f Mbit/s, up %s, HTTPS request %lu ms", via, down, us, (unsigned long)req_ms);
    }
    snprintf(last, sizeof last, "%s", t);
    say_line("%s", t);
    xSemaphoreGive(done);
    vTaskDelete(NULL);
}

static esp_err_t send_last(httpd_req_t *r) {
    httpd_resp_set_type(r, "text/plain");
    return httpd_resp_sendstr(r, last);
}
static esp_err_t run_and_send(httpd_req_t *r) {
    xSemaphoreTake(lk, portMAX_DELAY);
    say_line("speed test: measuring the uplink (about 15 s)");
    while (xSemaphoreTake(done, 0) == pdTRUE) {}
    if (xTaskCreate(run_task, "speedtest", 8192, NULL, 3, NULL) == pdPASS)   /* internal stack: TCP */
        xSemaphoreTake(done, pdMS_TO_TICKS(90000));
    else snprintf(last, sizeof last, "speed test: no memory for its task");
    xSemaphoreGive(lk);
    return send_last(r);
}
static esp_err_t st_get(httpd_req_t *r) {
    char q[32], v[8];
    bool run = httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK && httpd_query_key_value(q, "run", v, sizeof v) == ESP_OK && v[0] == '1';
    if (!run) return send_last(r);
    return web_async(r, run_and_send);            /* ~15 s: not on the server's task */
}

void speedtest_register(void *h) {
    if (!lk) { lk = xSemaphoreCreateMutex(); done = xSemaphoreCreateBinary(); }
    static const httpd_uri_t u = { .uri = "/api/speedtest", .method = HTTP_GET, .handler = st_get };
    web_reg((httpd_handle_t)h, &u);
}
