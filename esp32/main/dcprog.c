/*
 * New versions of the Dreamcast test program (tools/dccheck) over the W5500: dccheck asks the box at
 * start whether the newest test build has a newer dccheck, fetches its raw program (loaded at
 * 0x8c010000) through the box and starts it, so a new test needs no new disc image on the SD card.
 *
 *   GET /api/dccheck       plain text: "version <ver>\nsize <bytes>\n", or "none <why>\n"
 *   GET /api/dccheck.bin   the program (Content-Length set). The box passes it on from GitHub's
 *                          ci-binaries (update_model.h, latest.json's "dccheck") as it arrives.
 *
 * The Dreamcast has no TLS: the box does the HTTPS part, the Dreamcast plain HTTP on the cable's
 * network (192.168.98.1).
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "app.h"
#include "update_model.h"

#define DCP_JSON_MAX 2048
#define DCP_BIN_MAX  (640u * 1024u)             /* the most a dccheck may be (it is ~380 KB) */

static SemaphoreHandle_t lk;
/* small answers (latest.json) go into a buffer */
static struct { uint8_t *b; size_t n, cap; bool over; } dl;
static esp_err_t dl_ev(esp_http_client_event_t *e) {
    if (e->event_id != HTTP_EVENT_ON_DATA || esp_http_client_get_status_code(e->client) != 200) return ESP_OK;   /* redirects' bodies */
    if (dl.n + (size_t)e->data_len > dl.cap) { dl.over = true; return ESP_OK; }
    memcpy(dl.b + dl.n, e->data, (size_t)e->data_len); dl.n += (size_t)e->data_len;
    return ESP_OK;
}
/* the program goes straight on to the Dreamcast as it comes from GitHub: no copy of it in the box.
   Holding all ~390 KB in PSRAM first took PSRAM down to 12 KB (0.5.0.2) and failed when it had no
   piece that big (0.5.0.5: "largest free block 90 KB"). The answer's head goes out with GitHub's
   Content-Length at the first byte; dccheck refuses a body shorter than that (http_get_buf: -5). */
static struct { httpd_req_t *r; char ver[48]; int64_t len; size_t n; bool head, dc_gone, bad_len; } sm;
static bool dc_send(const void *p, size_t n) {
    const char *c = p;
    while (n) {
        int k = httpd_send(sm.r, c, n);
        if (k <= 0) return false;
        c += k; n -= (size_t)k;
    }
    return true;
}
static esp_err_t st_ev(esp_http_client_event_t *e) {
    if (e->event_id != HTTP_EVENT_ON_DATA || esp_http_client_get_status_code(e->client) != 200) return ESP_OK;
    if (sm.dc_gone || sm.bad_len) return ESP_OK;
    if (!sm.head) {
        int64_t cl = esp_http_client_get_content_length(e->client);
        if (cl < 1024 || cl > DCP_BIN_MAX) { sm.bad_len = true; sm.len = cl; return ESP_OK; }
        char h[200];
        int k = snprintf(h, sizeof h, "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %lu\r\n"
                         "X-Dccheck-Version: %s\r\nConnection: close\r\n\r\n", (unsigned long)cl, sm.ver);
        sm.head = true; sm.len = cl;
        if (!dc_send(h, (size_t)k)) { sm.dc_gone = true; return ESP_OK; }
    }
    if (!dc_send(e->data, (size_t)e->data_len)) { sm.dc_gone = true; return ESP_OK; }
    sm.n += (size_t)e->data_len;
    return ESP_OK;
}
/* HTTPS runs in a task of its own (internal stack: TCP connects assert on a PSRAM stack): the
   worker's stack has room for the answer, not for TLS too */
static struct { const char *url; int tmo, code; esp_err_t err; http_event_handle_cb ev; SemaphoreHandle_t done; } job;
static void job_task(void *a) {
    (void)a;
    esp_err_t e = ESP_OK;
    job.code = https_req(job.url, job.ev, job.tmo, "DC-PicoLink", NULL, &e);
    job.err = e;
    xSemaphoreGive(job.done);
    task_ext_end();
}
static int run(const char *url, http_event_handle_cb ev, int tmo) {
    if (!job.done) job.done = xSemaphoreCreateBinary();
    job.url = url; job.tmo = tmo; job.code = 0; job.ev = ev;
    if (!job.done || xTaskCreate(job_task, "dcprog", 8192, NULL, 3, NULL) != pdPASS) return -3;
    xSemaphoreTake(job.done, portMAX_DELAY);
    return job.code ? job.code : -1;
}
static int fetch(const char *url, uint8_t *b, size_t cap, size_t *n, int tmo) {
    dl.b = b; dl.n = 0; dl.cap = cap; dl.over = false;
    int c = run(url, dl_ev, tmo);
    *n = dl.n;
    return c == 200 && dl.over ? -2 : c;
}

/* what the newest test build offers: 0 = ok (ver, url), else why is set */
static int offer(char *ver, size_t vcap, char *url, size_t ucap, char *why, size_t wcap) {
    char *j = ext_alloc(DCP_JSON_MAX + 1);
    if (!j) { snprintf(why, wcap, "no memory"); return -1; }
    size_t n = 0;
    int c = fetch(UPD_TEST_URL, (uint8_t *)j, DCP_JSON_MAX, &n, 15000);
    if (c != 200) { snprintf(why, wcap, c == -1 ? "GitHub did not answer (no Internet?)" : "GitHub answered %d", c); free(j); return -1; }
    j[n] = 0;
    const char *w = upd_parse_dccheck(j, n, ver, vcap, url, ucap);
    free(j);
    if (w) { snprintf(why, wcap, "%s", w); return -1; }
    return 0;
}

static esp_err_t info_get(httpd_req_t *r) {
    if (!lk) lk = xSemaphoreCreateMutex();
    char ver[48], url[240], why[80] = "", t[160];
    xSemaphoreTake(lk, portMAX_DELAY);
    int e = offer(ver, sizeof ver, url, sizeof url, why, sizeof why);
    xSemaphoreGive(lk);
    if (e) snprintf(t, sizeof t, "none %s\n", why);
    else snprintf(t, sizeof t, "version %s\n", ver);
    httpd_resp_set_type(r, "text/plain");
    return httpd_resp_send(r, t, HTTPD_RESP_USE_STRLEN);
}

/* why GitHub's answer came out short, with the memory TLS needs */
static const char *why_short(void) {
    static char t[140];
    snprintf(t, sizeof t, "%s; internal RAM %u KB free, %u KB in one piece; PSRAM %u KB in one piece",
             job.err == ESP_OK ? "the connection ended early" : esp_err_to_name(job.err),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
    return t;
}
static esp_err_t bin_send(httpd_req_t *r);
static esp_err_t bin_get(httpd_req_t *r) { return web_async(r, bin_send); }   /* up to a minute: not on the server's task */
static esp_err_t bin_send(httpd_req_t *r) {
    if (!lk) lk = xSemaphoreCreateMutex();
    char ver[48], url[240], why[80] = "";
    xSemaphoreTake(lk, portMAX_DELAY);
    if (offer(ver, sizeof ver, url, sizeof url, why, sizeof why)) {
        xSemaphoreGive(lk);
        say_line("dccheck: no download for the Dreamcast: %s", why);
        httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, why);
        return ESP_FAIL;
    }
    say_line("dccheck: fetching %s for the Dreamcast", ver);
    memset(&sm, 0, sizeof sm);
    sm.r = r; snprintf(sm.ver, sizeof sm.ver, "%s", ver);
    int c = run(url, st_ev, 60000);
    if (!sm.head && !sm.bad_len) {                       /* nothing came (2026-12-13): nothing sent yet either, once more */
        say_line("dccheck: GitHub's answer had no data (%d, %s); trying again", c, why_short());
        c = run(url, st_ev, 60000);
    }
    esp_err_t ret = ESP_OK;
    if (sm.bad_len) {
        say_line("dccheck: GitHub gave no usable length (%ld bytes); nothing sent", (long)sm.len);
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "download from GitHub failed");
        ret = ESP_FAIL;
    } else if (!sm.head) {
        say_line("dccheck: the download failed (%d, %s)", c, why_short());
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "download from GitHub failed");
        ret = ESP_FAIL;
    } else if (sm.dc_gone) {
        say_line("dccheck: the Dreamcast stopped taking the program after %u of %lu KB", (unsigned)(sm.n / 1024), (unsigned long)(sm.len / 1024));
        ret = ESP_FAIL;
    } else if ((int64_t)sm.n != sm.len) {               /* the head is out: the connection closes short, dccheck refuses it */
        say_line("dccheck: GitHub's answer ended after %u of %lu KB (%s); the Dreamcast gets it short and keeps its version",
                 (unsigned)(sm.n / 1024), (unsigned long)(sm.len / 1024), why_short());
        ret = ESP_FAIL;
    } else {
        say_line("dccheck: %s (%u KB) sent to the Dreamcast", ver, (unsigned)(sm.n / 1024));
    }
    xSemaphoreGive(lk);
    return ret;
}

void dcprog_register(void *h) {
    static const httpd_uri_t u[] = {
        { .uri = "/api/dccheck", .method = HTTP_GET, .handler = info_get },
        { .uri = "/api/dccheck.bin", .method = HTTP_GET, .handler = bin_get },
    };
    for (size_t i = 0; i < sizeof u / sizeof u[0]; i++) web_reg((httpd_handle_t)h, &u[i]);
}
