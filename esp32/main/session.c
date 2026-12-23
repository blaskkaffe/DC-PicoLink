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

static esp_err_t chunk(httpd_req_t *r, const char *t, size_t n);
static esp_err_t chunks(httpd_req_t *r, const char *t) { return chunk(r, t, strlen(t)); }


/* ---- personal data out of shared logs (redact_model.h): on by default, the page can turn it off ---- */
#include "nvs.h"
#include "redact_model.h"
#include "sesssum_model.h"
#include "esp_heap_caps.h"
static int8_t priv = -1;
bool privacy_on(void) {
    if (priv < 0) {
        nvs_handle_t h; uint8_t v = 1;
        if (nvs_open("dcl", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "privacy", &v); nvs_close(h); }
        priv = v ? 1 : 0;
    }
    return priv == 1;
}
static char rw_ssid[34], rw_ap[8], rw_ip[16], rw_id[65], rw_id12[13];
static void words(rd_t *r) {
    memset(r, 0, sizeof *r);
    snprintf(rw_ssid, sizeof rw_ssid, "%s", wifi_sta_ssid());
    const char *ap = wifi_ap_name(), *d = strrchr(ap, '-');
    snprintf(rw_ap, sizeof rw_ap, "%s", d ? d + 1 : "");       /* the MAC's last bytes in "DC-PicoLink-DFF9" */
    uint32_t ip = pubip_get();
    rw_ip[0] = 0;
    if (ip) snprintf(rw_ip, sizeof rw_ip, "%lu.%lu.%lu.%lu", (unsigned long)(ip & 255), (unsigned long)(ip >> 8 & 255), (unsigned long)(ip >> 16 & 255), (unsigned long)(ip >> 24));
    dcnow_own_id(rw_id);
    snprintf(rw_id12, sizeof rw_id12, "%.12s", rw_id);
    rd_add(r, rw_ssid, "<home wifi>");
    rd_add(r, rw_ip, "<public ip>");
    rd_add(r, rw_id, "<dcnow id>");
    rd_add(r, rw_id12, "<dcnow id>");
    if (strlen(rw_ap) >= 4) rd_add(r, rw_ap, "xxxx");
}
/* the page's copy buttons hide the same words (web.c cpgo) */
static esp_err_t get_privacy(httpd_req_t *r) {
    rd_t w; words(&w);
    char b[600]; int o = snprintf(b, sizeof b, "{\"on\":%s,\"words\":[", privacy_on() ? "true" : "false");
    for (int i = 0; i < w.n && o < (int)sizeof b - 100; i++) {
        char e[80]; json_escape(e, sizeof e, w.find[i], strlen(w.find[i]));
        o += snprintf(b + o, sizeof b - (size_t)o, "%s[\"%s\",\"%s\"]", i ? "," : "", e, w.with[i]);
    }
    snprintf(b + o, sizeof b - (size_t)o, "]}");
    httpd_resp_set_type(r, "application/json");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    return httpd_resp_sendstr(r, b);
}
static esp_err_t post_privacy(httpd_req_t *r) {
    char q[16] = "", v[4] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK && httpd_query_key_value(q, "on", v, sizeof v) == ESP_OK) {
        priv = v[0] == '1';
        nvs_handle_t h;
        if (nvs_open("dcl", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "privacy", (uint8_t)priv); nvs_commit(h); nvs_close(h); }
        say_line("shared logs: personal data %s", priv ? "hidden (Wi-Fi name, public address, IDs)" : "shown as it is");
    }
    return get_privacy(r);
}

/* the download, through the redaction when it is on: bytes wait in `pend` until a word cut between
   two pieces is whole (the longest word's length is kept back), then go out replaced */
static char *pend; static size_t pend_n; static rd_t pend_w; static bool pend_on;
#define PEND_CAP 12288
static esp_err_t flush_pend(httpd_req_t *r, bool all) {
    if (!pend_on || !pend_n) return ESP_OK;
    /* replace in the whole buffer first: a word cut at its end lies within the last `keep` bytes and
       stays for the next piece (the replacements never match a word themselves) */
    pend_n = rd_apply(&pend_w, pend, pend_n, PEND_CAP + 1024);
    size_t keep = all ? 0 : rd_keep(&pend_w), m = pend_n > keep ? pend_n - keep : 0;
    if (!m) return ESP_OK;
    esp_err_t e = httpd_resp_send_chunk(r, pend, (ssize_t)m);
    memmove(pend, pend + m, pend_n - m); pend_n -= m;
    return e;
}
static esp_err_t chunk(httpd_req_t *r, const char *t, size_t n) {
    if (!pend_on) return httpd_resp_send_chunk(r, t, (ssize_t)n);
    while (n) {
        size_t room = PEND_CAP - pend_n, c = n < room ? n : room;
        memcpy(pend + pend_n, t, c); pend_n += c; t += c; n -= c;
        if (pend_n > PEND_CAP / 2) { esp_err_t e = flush_pend(r, false); if (e != ESP_OK) return e; }
    }
    return ESP_OK;
}
static esp_err_t get_session(httpd_req_t *r) {
    pend_on = privacy_on() && (pend = ext_alloc(PEND_CAP + 1024)) != NULL;
    pend_n = 0;
    if (pend_on) words(&pend_w);
    char *b = malloc(4096);
    if (!b) { if (pend_on) { free(pend); pend = NULL; pend_on = false; } return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "memory"); }
    httpd_resp_set_type(r, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(r, "Content-Disposition", "attachment; filename=\"dc-picolink-session.txt\"");
    int k = snprintf(b, 4096, "DC-PicoLink testing session\nesp32 %s, up %llus\n\n",
                     esp_app_get_description()->version, (unsigned long long)(esp_timer_get_time() / 1000000));
    esp_err_t e = chunk(r, b, (size_t)k);
    /* the summary: the session's text once through sesssum_model.h */
    sm_t *sm = e == ESP_OK ? ext_alloc(sizeof *sm) : NULL;
    if (sm) {
        uint32_t so = 0, sl = 1;
        while (sl) { size_t n = session_read(so, b, 4096, &sl); if (!n) break; sm_feed(sm, b, (uint32_t)n); so += (uint32_t)n; }
        e = chunks(r, "== summary ==\n");
        if (e == ESP_OK) e = chunk(r, b, sm_text(sm, b, 4096));
        free(sm);
    }
    if (e == ESP_OK) {
        k = snprintf(b, 4096, "Memory now / lowest since the start: PSRAM %u / %u KB, internal %u / %u KB\n\n",
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024), (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM) / 1024),
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024), (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024));
        e = chunk(r, b, (size_t)k);
    }
    /* the box's state now, as the page shows it */
    static const struct { const char *name; size_t (*f)(char *, size_t); } st[] = {
        { "update", update_info_json }, { "net", net_info_json }, { "vpn", vpn_info_json },
        { "cable network", eth_info_json }, { "wifi", wifi_info_json }, { "wired", wired_info_json },
        { "usb modem", usbmodem_info_json }, { "dcnet", dcnet_info_json },
        { "saves: flash and cloud", store_info_json }, { "virtual SD card", vcard_info_json }, { "game, saves, free space", sdfs_info_json },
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
    if (e == ESP_OK) e = chunks(r, pend_on ? "\n== end (personal data hidden: Wi-Fi name, public address, IDs; a setting on the page shows them) ==\n" : "\n== end ==\n");
    if (e == ESP_OK) e = flush_pend(r, true);
    if (pend_on) { free(pend); pend = NULL; pend_on = false; }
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
        { .uri = "/api/privacy", .method = HTTP_GET, .handler = get_privacy },
        { .uri = "/api/privacy", .method = HTTP_POST, .handler = post_privacy },
    };
    for (size_t i = 0; i < sizeof u / sizeof u[0]; i++) web_reg((httpd_handle_t)h, &u[i]);
}
