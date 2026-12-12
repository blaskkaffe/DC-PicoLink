/*
 * The testing session as one file (owner's request, 2026-12-12): GET /api/session.txt gives the
 * versions and the box's state now, then everything since the last clear (or the start): every
 * status line of both boards, every Dreamcast test report as it came in, and the serial bytes as
 * text while "Record the serial bytes" is on (main.c keeps them in a 384 KB ring, and the newest
 * ~120 KB also in flash, so a restart of the box keeps them: sesslog_model.h). The traffic
 * log stays its own file (.pcapng). POST /api/session clears it, to start a new session.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_timer.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "app.h"

static esp_err_t chunk(httpd_req_t *r, const char *t, size_t n) { return httpd_resp_send_chunk(r, t, (ssize_t)n); }
static esp_err_t chunks(httpd_req_t *r, const char *t) { return chunk(r, t, strlen(t)); }

static esp_err_t get_session(httpd_req_t *r) {
    char *b = malloc(4096);
    if (!b) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    httpd_resp_set_type(r, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(r, "Content-Disposition", "attachment; filename=\"dc-picolink-session.txt\"");
    int k = snprintf(b, 4096, "DC-PicoLink testing session\nesp32 %s, up %llus\n\n",
                     esp_app_get_description()->version, (unsigned long long)(esp_timer_get_time() / 1000000));
    esp_err_t e = chunk(r, b, (size_t)k);
    /* the box's state now, as the page shows it */
    static const struct { const char *name; size_t (*f)(char *, size_t); } st[] = {
        { "update", update_info_json }, { "net", net_info_json }, { "vpn", vpn_info_json },
        { "cable network", eth_info_json }, { "wifi", wifi_info_json }, { "wired", wired_info_json },
        { "usb modem", usbmodem_info_json }, { "dcnet", dcnet_info_json },
    };
    for (size_t i = 0; e == ESP_OK && i < sizeof st / sizeof st[0]; i++) {
        k = snprintf(b, 4096, "== %s ==\n", st[i].name);
        size_t cap = 4096 - (size_t)k - 2, got = st[i].f(b + k, cap);
        if (got > cap - 1) got = cap - 1;                  /* a cut answer (snprintf's length) */
        size_t n = (size_t)k + got;
        b[n++] = '\n';
        e = chunk(r, b, n);
    }
    if (e == ESP_OK) { size_t n = link_cable_info(b, 4094); if (n > 4093) n = 4093; b[n++] = '\n'; e = chunks(r, "== cable ==\n"); if (e == ESP_OK) e = chunk(r, b, n); }
    if (e == ESP_OK) e = chunks(r, "\n== the session: status lines, Dreamcast test reports, serial bytes ==\n");
    uint32_t off = 0, left = 1;
    while (e == ESP_OK && left) {
        size_t n = session_read(off, b, 4096, &left);
        if (!n) break;
        e = chunk(r, b, n);
        off += (uint32_t)n;
    }
    if (e == ESP_OK) e = chunks(r, "\n== end ==\n");
    free(b);
    if (e == ESP_OK) e = httpd_resp_send_chunk(r, NULL, 0);
    return e;
}

static esp_err_t post_session(httpd_req_t *r) {
    session_clear();
    say_line("session: cleared on the page; a new testing session starts here");
    return httpd_resp_sendstr(r, "cleared");
}

void session_register(void *h) {
    static const httpd_uri_t u[] = {
        { .uri = "/api/session.txt", .method = HTTP_GET, .handler = get_session },
        { .uri = "/api/session", .method = HTTP_POST, .handler = post_session },
    };
    for (size_t i = 0; i < sizeof u / sizeof u[0]; i++) httpd_register_uri_handler((httpd_handle_t)h, &u[i]);
}
