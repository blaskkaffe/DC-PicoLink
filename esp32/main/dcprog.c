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
#define DCP_BIN_MAX  (640u * 1024u)             /* dccheck is ~380 KB; PSRAM has ~800 KB free */

static SemaphoreHandle_t lk;
static struct { uint8_t *b; size_t n, cap; bool over; } dl;
static esp_err_t dl_ev(esp_http_client_event_t *e) {
    if (e->event_id != HTTP_EVENT_ON_DATA || esp_http_client_get_status_code(e->client) != 200) return ESP_OK;   /* redirects' bodies */
    if (dl.n + (size_t)e->data_len > dl.cap) { dl.over = true; return ESP_OK; }
    memcpy(dl.b + dl.n, e->data, (size_t)e->data_len); dl.n += (size_t)e->data_len;
    return ESP_OK;
}
/* HTTPS runs in a task of its own: TLS needs more stack than the web server's task has left */
static struct { const char *url; int tmo, code; SemaphoreHandle_t done; } job;
static void job_task(void *a) {
    (void)a;
    esp_err_t e;
    job.code = https_req(job.url, dl_ev, job.tmo, "DC-PicoLink", NULL, &e);
    xSemaphoreGive(job.done);
    vTaskDelete(NULL);
}
static int fetch(const char *url, uint8_t *b, size_t cap, size_t *n, int tmo) {
    dl.b = b; dl.n = 0; dl.cap = cap; dl.over = false;
    if (!job.done) job.done = xSemaphoreCreateBinary();
    job.url = url; job.tmo = tmo; job.code = 0;
    if (!job.done || xTaskCreate(job_task, "dcprog", 8192, NULL, 3, NULL) != pdPASS) return -3;
    xSemaphoreTake(job.done, portMAX_DELAY);
    *n = dl.n;
    if (!job.code) return -1;
    if (job.code == 200 && dl.over) return -2;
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

static esp_err_t bin_get(httpd_req_t *r) {
    if (!lk) lk = xSemaphoreCreateMutex();
    char ver[48], url[240], why[80] = "";
    xSemaphoreTake(lk, portMAX_DELAY);
    if (offer(ver, sizeof ver, url, sizeof url, why, sizeof why)) {
        xSemaphoreGive(lk);
        httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, why);
        return ESP_FAIL;
    }
    uint8_t *b = heap_caps_malloc(DCP_BIN_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) {
        xSemaphoreGive(lk);
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory for the program");
        return ESP_FAIL;
    }
    say_line("dccheck: fetching %s for the Dreamcast", ver);
    size_t n = 0;
    int c = fetch(url, b, DCP_BIN_MAX, &n, 60000);
    esp_err_t ret;
    if (c != 200 || n < 1024) {
        say_line("dccheck: the download failed (%d, %u bytes)", c, (unsigned)n);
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
    xSemaphoreGive(lk);
    return ret;
}

void dcprog_register(void *h) {
    static const httpd_uri_t u[] = {
        { .uri = "/api/dccheck", .method = HTTP_GET, .handler = info_get },
        { .uri = "/api/dccheck.bin", .method = HTTP_GET, .handler = bin_get },
    };
    for (size_t i = 0; i < sizeof u / sizeof u[0]; i++) httpd_register_uri_handler((httpd_handle_t)h, &u[i]);
}
