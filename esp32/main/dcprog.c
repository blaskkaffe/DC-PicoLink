/*
 * New versions of the Dreamcast test program (tools/dccheck) over the W5500: dccheck asks the box at
 * start whether the newest test build has a newer dccheck, fetches its raw program (loaded at
 * 0x8c010000) through the box and starts it, so a new test needs no new disc image on the SD card.
 *
 *   GET /api/dccheck       plain text: "version <ver>\nsize <bytes>\n", or "none <why>\n"
 *   GET /api/dccheck.bin   the program (Content-Length set). The box fetches it from GitHub's
 *                          ci-binaries (update_model.h, latest.json's "dccheck") into PSRAM, sends it
 *                          and frees it again.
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
#define DCP_BIN_GUESS (512u * 1024u)            /* when GitHub gives no length */

static SemaphoreHandle_t lk;
/* b NULL with alloc set: the buffer is taken at the first byte, as big as GitHub's Content-Length
   says (the traffic log, the VPN and the save backups share PSRAM: 640 KB in one piece was often
   not there, 2026-12-11) */
static struct { uint8_t *b; size_t n, cap; bool over, alloc, nomem, sized; } dl;
static esp_err_t dl_ev(esp_http_client_event_t *e) {
    if (e->event_id != HTTP_EVENT_ON_DATA || esp_http_client_get_status_code(e->client) != 200) return ESP_OK;   /* redirects' bodies */
    if (!dl.b && dl.alloc && !dl.nomem && !dl.over) {
        int64_t cl = esp_http_client_get_content_length(e->client);
        size_t want = cl > 0 ? (size_t)cl : DCP_BIN_GUESS;
        if (want > DCP_BIN_MAX) { dl.over = true; return ESP_OK; }
        dl.b = heap_caps_malloc(want, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!dl.b) { dl.nomem = true; dl.cap = want; return ESP_OK; }
        dl.cap = want; dl.sized = cl > 0;
    }
    if (!dl.b) return ESP_OK;
    if (dl.n + (size_t)e->data_len > dl.cap) { dl.over = true; return ESP_OK; }
    memcpy(dl.b + dl.n, e->data, (size_t)e->data_len); dl.n += (size_t)e->data_len;
    return ESP_OK;
}
/* HTTPS runs in a task of its own: TLS needs more stack than the web server's task has left */
static struct { const char *url; int tmo, code; esp_err_t err; SemaphoreHandle_t done; } job;
static void job_task(void *a) {
    (void)a;
    esp_err_t e = ESP_OK;
    job.code = https_req(job.url, dl_ev, job.tmo, "DC-PicoLink", NULL, &e);
    job.err = e;
    xSemaphoreGive(job.done);
    vTaskDelete(NULL);
}
static int fetch(const char *url, uint8_t *b, size_t cap, size_t *n, int tmo) {
    dl.b = b; dl.n = 0; dl.cap = cap; dl.over = false; dl.alloc = !b; dl.nomem = false; dl.sized = false;
    if (!job.done) job.done = xSemaphoreCreateBinary();
    job.url = url; job.tmo = tmo; job.code = 0;
    if (!job.done || xTaskCreate(job_task, "dcprog", 8192, NULL, 3, NULL) != pdPASS) return -3;
    xSemaphoreTake(job.done, portMAX_DELAY);
    *n = dl.n;
    if (!job.code) return -1;
    if (job.code == 200 && dl.over) return -2;
    if (job.code == 200 && dl.nomem) return -4;
    return job.code;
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

/* why a download came out short, with the memory a TLS record needs (internal RAM) */
static const char *why_short(void) {
    static char t[120];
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
    size_t n = 0;
    int c = fetch(url, NULL, 0, &n, 60000);              /* the buffer is taken at the right size */
    /* 200 with nothing or a part (2026-12-13: 0 bytes, then 15 of 387 KB: GitHub's 16 KB TLS records
       need 16 KB of internal RAM each with mbedTLS's buffers there; esp_http_client then says ESP_OK
       for the part. The buffers are in PSRAM since 0.5.0.6): once more */
    if (c == 200 && !dl.nomem && !dl.over && (n == 0 || (dl.sized && n != dl.cap))) {
        say_line("dccheck: GitHub's answer ended after %u of %u bytes (%s); trying again", (unsigned)n, (unsigned)dl.cap, why_short());
        free(dl.b); dl.b = NULL;
        c = fetch(url, NULL, 0, &n, 60000);
    }
    uint8_t *b = dl.b;
    esp_err_t ret;
    if (c == -4) {
        say_line("dccheck: no memory for the program (%u KB wanted, %u KB the largest free block)",
                 (unsigned)(dl.cap / 1024), (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) / 1024));
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory for the program");
        ret = ESP_FAIL;
    } else if (c != 200 || n < 1024 || (dl.sized && n != dl.cap)) {
        say_line("dccheck: the download failed (%d, %u of %u bytes, %s)", c, (unsigned)n, (unsigned)dl.cap, why_short());
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "download from GitHub failed");
        ret = ESP_FAIL;
    } else {
        char v[64]; snprintf(v, sizeof v, "%s", ver);
        httpd_resp_set_type(r, "application/octet-stream");
        httpd_resp_set_hdr(r, "X-Dccheck-Version", v);
        ret = httpd_resp_send(r, (const char *)b, (ssize_t)n);
        say_line("dccheck: %s (%u KB) %s", ver, (unsigned)(n / 1024), ret == ESP_OK ? "sent to the Dreamcast" : "not fully sent");
    }
    free(b);
    dl.b = NULL;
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
