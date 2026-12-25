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
#include "esp_timer.h"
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


/* ---- dccheck's automatic test run ----
   GET  /api/testplan          the plan for dccheck: "source <github|page>\nauto <0|1>\n" then one step a line.
                               The plan is tools/dccheck/testplan.txt of the newest test build (CI puts it in
                               ci-binaries' dctest/), unless the page set its own.
   GET  /api/testplan?state=1  one line for the page: armed, running step i of n, done (no HTTPS).
   POST /api/testplan?arm=1|0  the next dccheck start runs the plan on its own (once).
   POST /api/testplan          with a body: the page's own plan (an empty body: back to GitHub's).
   POST /api/testplan?started=<n>  dccheck starts the run: a new session, the plan disarmed.
   POST /api/testplan?step=<i>&of=<n>&name=<step>  dccheck's progress.
   dccheck's summary report (sec "auto") ends the run (dclog.c -> testplan_done). */
#define TP_MAX 4096
static char *tp_page;                         /* the page's plan (PSRAM), NULL = GitHub's */
static char *tp_cache; static size_t tp_cache_n;   /* GitHub's plan as last fetched (PSRAM): served when GitHub is slow or down
                                                 (dccheck then missed the armed run, 2026-12-17) */
static bool tp_armed;
static char tp_state[120] = "no automatic run yet";
bool testplan_armed(void) { return tp_armed; }
static int64_t tp_t;                          /* the last step's start */
/* a Dreamcast switched off in the middle, or a dccheck that hangs, ends the run: it stayed "running" until the box
   restarted, and the page showed the test instead of the game */
bool testplan_running(void) {
    if (strncmp(tp_state, "running", 7)) return false;
    if (!dc_is_off() && esp_timer_get_time() - tp_t < 15LL * 60 * 1000000) return true;
    char was[60]; snprintf(was, sizeof was, "%.59s", tp_state + 7);
    snprintf(tp_state, sizeof tp_state, "stopped before its end (last%s)", was);
    say_line("automatic test run: stopped before its end (last%s)", was);
    return false;
}
void testplan_done(const char *result) {
    snprintf(tp_state, sizeof tp_state, "done: %s. Download the session log (or Copy log) for the results", result);
    say_line("automatic test run: done (%s); the session log has every report", result);
}
static esp_err_t tp_send(httpd_req_t *r) {
    if (!lk) lk = xSemaphoreCreateMutex();
    char *b = ext_alloc(TP_MAX + 64);
    if (!b) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    int o = 0; size_t n = 0; const char *src = "page";
    if (tp_page) {
        o = snprintf(b, TP_MAX + 64, "source page\nauto %d\n", tp_armed ? 1 : 0);
        n = strlen(tp_page); if (n > TP_MAX) n = TP_MAX;
        memcpy(b + o, tp_page, n);
    } else {
        src = "github";
        o = snprintf(b, TP_MAX + 64, "source github\nauto %d\n", tp_armed ? 1 : 0);
        xSemaphoreTake(lk, portMAX_DELAY);
        int c = fetch(UPD_TEST_BASE "dctest/testplan.txt", (uint8_t *)b + o, TP_MAX, &n, 15000);
        xSemaphoreGive(lk);
        if (c == 200 && n) {
            if (!tp_cache) tp_cache = ext_alloc(TP_MAX);
            if (tp_cache) { memcpy(tp_cache, b + o, n); tp_cache_n = n; }
        } else if (tp_cache && tp_cache_n) {
            o = snprintf(b, TP_MAX + 64, "source github (kept copy: GitHub answered %d)\nauto %d\n", c, tp_armed ? 1 : 0);
            memcpy(b + o, tp_cache, tp_cache_n); n = tp_cache_n;
        } else { n = 0; o = snprintf(b, TP_MAX + 64, "none GitHub answered %d (no Internet, or no plan in the newest test build)\nauto %d\n", c, tp_armed ? 1 : 0); }
    }
    (void)src;
    httpd_resp_set_type(r, "text/plain");
    esp_err_t e = httpd_resp_send(r, b, (ssize_t)((size_t)o + n));
    free(b);
    return e;
}
static esp_err_t tp_get(httpd_req_t *r) {
    char q[32] = "", v[4] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK && httpd_query_key_value(q, "state", v, sizeof v) == ESP_OK) {
        char t[200];
        snprintf(t, sizeof t, "%s%s", tp_armed ? "armed: the next dccheck start runs the plan on its own. " : "", tp_state);
        httpd_resp_set_type(r, "text/plain");
        httpd_resp_set_hdr(r, "Cache-Control", "no-store");
        return httpd_resp_sendstr(r, t);
    }
    return web_async(r, tp_send);                /* GitHub: not on the server's task */
}
static esp_err_t tp_post(httpd_req_t *r) {
    char q[96] = "", v[24] = "", nm[24] = "";
    bool hq = httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK;
    httpd_resp_set_type(r, "text/plain");
    if (hq && httpd_query_key_value(q, "arm", v, sizeof v) == ESP_OK) {
        tp_armed = v[0] == '1';
        if (tp_armed) snprintf(tp_state, sizeof tp_state, "waiting for dccheck to start (plan from %s)", tp_page ? "the page" : "GitHub");
        say_line("automatic test run: %s", tp_armed ? "armed; the next dccheck start runs the plan" : "disarmed");
        return httpd_resp_sendstr(r, tp_armed ? "armed: start dccheck (or reset the Dreamcast) and it runs the plan on its own"
                                              : "disarmed");
    }
    if (hq && httpd_query_key_value(q, "started", v, sizeof v) == ESP_OK) {
        tp_armed = false;
        session_clear();
        say_line("automatic test run: started, %s steps; this session has its results", v);
        tp_t = esp_timer_get_time();
        snprintf(tp_state, sizeof tp_state, "running: %s steps", v);
        return httpd_resp_sendstr(r, "ok\n");
    }
    if (hq && httpd_query_key_value(q, "step", v, sizeof v) == ESP_OK) {
        char of[8] = "?";
        httpd_query_key_value(q, "of", of, sizeof of);
        httpd_query_key_value(q, "name", nm, sizeof nm);
        for (char *c = nm; *c; c++) if (*c == '+') *c = ' ';
        tp_t = esp_timer_get_time();
        snprintf(tp_state, sizeof tp_state, "running: step %s of %s (%s)", v, of, nm);
        say_line("automatic test run: step %s of %s: %s", v, of, nm);
        return httpd_resp_sendstr(r, "ok\n");
    }
    /* the page's own plan */
    size_t len = r->content_len < TP_MAX ? r->content_len : TP_MAX, got = 0;
    char *p = len ? ext_alloc(len + 1) : NULL;
    if (len && !p) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    int waits = 0;
    while (got < len) {
        int k = httpd_req_recv(r, p + got, len - got);
        if (k == HTTPD_SOCK_ERR_TIMEOUT) { if (++waits >= 3) break; continue; }
        if (k <= 0) break;
        got += (size_t)k;
    }
    free(tp_page);
    tp_page = NULL;
    if (p && got) { p[got] = 0; tp_page = p; } else free(p);
    say_line("automatic test run: %s", tp_page ? "the page's plan is used" : "GitHub's plan is used");
    return httpd_resp_sendstr(r, tp_page ? "plan saved (until the box restarts)" : "GitHub's plan is used again");
}

void dcprog_register(void *h) {
    static const httpd_uri_t u[] = {
        { .uri = "/api/dccheck", .method = HTTP_GET, .handler = info_get },
        { .uri = "/api/dccheck.bin", .method = HTTP_GET, .handler = bin_get },
        { .uri = "/api/testplan", .method = HTTP_GET, .handler = tp_get },
        { .uri = "/api/testplan", .method = HTTP_POST, .handler = tp_post },
    };
    for (size_t i = 0; i < sizeof u / sizeof u[0]; i++) web_reg((httpd_handle_t)h, &u[i]);
}
