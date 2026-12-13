/*
 * Test reports from the Dreamcast's test program (tools/dccheck): each run POSTs its report to
 * /api/dclog?sec=<path> (serial, w5500, modem, bba, ...); the page shows all of them with a copy
 * button, and "Copy log" takes them too. One report per path (a new run of the same path replaces
 * it), at most DCLOG_MAX bytes each, in RAM until the next restart. The box puts its own view on
 * top of each one: its firmware, the cable's, and what it saw of the link at that moment.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "app.h"

#define DCLOG_SECS 10                  /* serial, w5500, modem, bba, speed, sd, switch, auto ... */
#define DCLOG_MAX  24576               /* a speed run's report is ~15 KB: 6 KB cut it short (2026-12-13); PSRAM */

static struct { char sec[12]; char *txt; size_t n; } rep[DCLOG_SECS];
static SemaphoreHandle_t lk;

static bool sec_ok(const char *s) {
    if (!s[0]) return false;
    for (const char *c = s; *c; c++) if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-')) return false;
    return true;
}

esp_err_t dclog_post(httpd_req_t *r) {
    if (!lk) lk = xSemaphoreCreateMutex();
    char q[64] = "", sec[12] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) != ESP_OK || httpd_query_key_value(q, "sec", sec, sizeof sec) != ESP_OK || !sec_ok(sec)) {
        httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "sec");
        return ESP_FAIL;
    }
    size_t len = r->content_len < DCLOG_MAX - 600 ? r->content_len : DCLOG_MAX - 600;
    char *t = ext_alloc(DCLOG_MAX);
    if (!t) { httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "memory"); return ESP_FAIL; }
    char ci[512]; size_t cn = link_cable_info(ci, sizeof ci);
    const char *cv = strstr(ci, "hello.version ");
    char cver[48] = "?";
    if (cn && cv) { cv += 14; size_t k = strcspn(cv, "\n"); if (k >= sizeof cver) k = sizeof cver - 1; memcpy(cver, cv, k); cver[k] = 0; }
    link_stats_t ls; link_get_stats(&ls);
    int o = snprintf(t, DCLOG_MAX, "== %s: received %llus after start; esp32 %s; cable %s; link %s, good %lu crc_bad %lu lost %lu\n",
                     sec, (unsigned long long)(esp_timer_get_time() / 1000000), esp_app_get_description()->version, cver,
                     link_is_up() ? "up" : "down", (unsigned long)ls.good, (unsigned long)ls.crc_bad, (unsigned long)ls.lost);
    size_t got = 0; int waits = 0;
    while (got < len) {
        int k = httpd_req_recv(r, t + o + got, len - got);
        /* the web server's one task waits here: a Dreamcast that stops sending (its call ended,
           KallistiOS's TCP stuck) must not hold the page for good; 3 timeouts (~15 s) end it */
        if (k == HTTPD_SOCK_ERR_TIMEOUT) { if (++waits >= 3) break; continue; }
        if (k <= 0) break;
        waits = 0;
        got += (size_t)k;
    }
    size_t n = (size_t)o + got;
    if (n && t[n - 1] != '\n' && n < DCLOG_MAX - 1) t[n++] = '\n';
    t[n] = 0;
    /* the first line of the Dreamcast's report: "RESULT pass=.. fail=.. skip=.." */
    const char *res = strstr(t + o, "RESULT ");
    char rl[80] = "";
    if (res) { size_t k = strcspn(res, "\n"); if (k >= sizeof rl) k = sizeof rl - 1; memcpy(rl, res, k); rl[k] = 0; }
    xSemaphoreTake(lk, portMAX_DELAY);
    int slot = -1;
    for (int i = 0; i < DCLOG_SECS; i++) if (rep[i].txt && !strcmp(rep[i].sec, sec)) slot = i;
    for (int i = 0; i < DCLOG_SECS && slot < 0; i++) if (!rep[i].txt) slot = i;
    if (slot < 0) slot = 0;
    free(rep[slot].txt);
    char *shrunk = heap_caps_realloc(t, n + 1, MALLOC_CAP_SPIRAM);
    rep[slot].txt = shrunk ? shrunk : t; rep[slot].n = n;
    strlcpy(rep[slot].sec, sec, sizeof rep[slot].sec);
    xSemaphoreGive(lk);
    say_line("Dreamcast test report (%s) received: %s", sec, rl[0] ? rl + 7 : "no result line");
    if (!strcmp(sec, "auto")) testplan_done(rl[0] ? rl + 7 : "no result line");   /* dcprog.c: the automatic run's summary */
    xSemaphoreTake(lk, portMAX_DELAY);                  /* the whole report into the session file */
    if (rep[slot].txt) { session_put("---- dccheck report ----\n", 25); session_put(rep[slot].txt, rep[slot].n); session_put("---- end of report ----\n", 25); }
    xSemaphoreGive(lk);
    httpd_resp_set_type(r, "text/plain");
    return httpd_resp_sendstr(r, "ok\n");
}

esp_err_t dclog_get(httpd_req_t *r) {
    if (!lk) lk = xSemaphoreCreateMutex();
    httpd_resp_set_type(r, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    xSemaphoreTake(lk, portMAX_DELAY);
    for (int i = 0; i < DCLOG_SECS; i++) {
        if (!rep[i].txt) continue;
        if (httpd_resp_send_chunk(r, rep[i].txt, (ssize_t)rep[i].n) != ESP_OK) break;
    }
    xSemaphoreGive(lk);
    return httpd_resp_send_chunk(r, NULL, 0);
}
