/*
 * The traffic log: every packet between the Dreamcast and this box (tracelog_model.h), on the page
 * as one line each, as a pcapng file to download (Wireshark), and saved to the SD card in the
 * cable's slot. Switched on the page; the switches are kept over a restart.
 *
 * Callers (all non-blocking: a spinlock around short copies, never a wait):
 *   ppp_srv.c   bytes from and to the Dreamcast on serial calls, USB modem calls
 *   dc_eth.c    frames on the cable's W5500 network
 *   wired.c     frames on the wired port when it is the BBA socket
 * The ring is in PSRAM when there is some (1 MiB), else 48 KiB of internal memory.
 *
 * To the SD card: a file per start of the log, folder DCPLINK, saved every minute while there is
 * something new, when a call ends and when the Dreamcast is switched off. Only in a pause of the
 * Dreamcast's own SD use (5 s without a request): a program in the middle of its card work (a
 * dccheck test writing and reading back a file) is not interrupted, and one that keeps the card's
 * file system open between such bursts has to read it again (dccheck mounts it for each test).
 * The card is taken as the page takes it for an upload (sdfs.c): the Dreamcast first.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "nvs.h"
#include "esp_app_desc.h"
#include "tracelog_model.h"
#include "app.h"

/* PSRAM budget (2 MB, 2026-12-13): this ring, the session's 384 KB, the save backups' buffers
   (~300 KB when on), TLS (all in PSRAM), task stacks and Wi-Fi/lwIP buffers. 1 MB here left too
   little at peaks (0.5.0.2: 12 KB free); 512 KB (768 until 0.5.0.25: the virtual SD card needs
   570 KB while it keeps a save) still holds minutes of a game with every serial
   byte, and the SD card gets it every minute. */
#define RING_PSRAM   (512u * 1024u)
#define RING_SMALL   (256u * 1024u)
#define SD_EVERY_US  (60LL * 1000000)
#define SD_QUIET_US  (5LL * 1000000)     /* the Dreamcast left the card alone this long: between its card jobs */
#define SD_RETRY_US  (30LL * 1000000)
#define SD_FOLDER    "DCPLINK"

static tlog_t tl;
static uint8_t *ring;
static uint32_t ring_cap;
static portMUX_TYPE mx = portMUX_INITIALIZER_UNLOCKED;
static volatile bool on, raw, to_sd;
static volatile bool session_end, save_now;
static uint32_t log_no;                 /* file number of this start of the log; 0 = no file yet */
static tl_cur_t sd_cur;                 /* the next record for the card */
static uint32_t sd_saved, sd_lost, sd_saves;
static char sd_err[80];
static int64_t sd_last_us, sd_fail_us;
static uint32_t gen;                    /* the ring was emptied: page readers start again */
static volatile bool saving;

static void save_u8(const char *k, uint8_t v) {
    nvs_handle_t h;
    if (nvs_open("dcl", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, k, v); nvs_commit(h); nvs_close(h); }
}

static bool ring_alloc(void) {
    if (ring) return true;
    uint32_t cap = RING_PSRAM;
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= cap + 256 * 1024)
        ring = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ring) { cap = RING_SMALL; ring = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }   /* never internal RAM */
    if (!ring) return false;
    ring_cap = cap;
    taskENTER_CRITICAL(&mx);
    tlog_init(&tl, ring, cap);
    tl.raw = raw;
    taskEXIT_CRITICAL(&mx);
    sd_cur = (tl_cur_t){ 0 }; log_no = 0; sd_saved = sd_lost = 0; gen++;
    return true;
}

static void set_on(bool v) {
    if (v && !ring_alloc()) { say_line("traffic log: no memory for it"); v = false; }
    if (!v && ring) {
        taskENTER_CRITICAL(&mx);
        uint8_t *b = ring; ring = NULL;
        tlog_init(&tl, NULL, 0);
        on = false;
        taskEXIT_CRITICAL(&mx);
        free(b);
    }
    on = v;
}

void tracelog_init(void) {
    nvs_handle_t h; uint8_t a = 0, b = 0, c = 0;
    if (nvs_open("dcl", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "tl_on", &a); nvs_get_u8(h, "tl_raw", &b); nvs_get_u8(h, "tl_sd", &c);
        nvs_close(h);
    }
    raw = b; to_sd = c;
    if (a) {
        set_on(true);
        if (on) say_line("traffic log: on (%lu KB in memory%s%s)", (unsigned long)(ring_cap >> 10), raw ? ", every serial byte" : "",
                         to_sd ? ", saved to the SD card" : "");
    }
}

/* ---- the callers ---- */
void tracelog_serial(bool modem, bool from_dc, const uint8_t *p, size_t n) {
    if (!on) return;
    uint64_t t = (uint64_t)esp_timer_get_time();
    taskENTER_CRITICAL(&mx);
    tlog_serial(&tl, modem, from_dc, t, p, n);
    taskEXIT_CRITICAL(&mx);
}

void tracelog_eth(bool bba, bool from_dc, const uint8_t *p, size_t n) {
    if (!on) return;
    uint64_t t = (uint64_t)esp_timer_get_time();
    taskENTER_CRITICAL(&mx);
    tlog_add(&tl, bba ? TL_IF_BBA : TL_IF_W5500, from_dc ? TL_FROM_DC : 0, t, p, n);
    taskEXIT_CRITICAL(&mx);
}

/* a call or a Dreamcast session ended: the decoders start clean, the card gets what is new */
void tracelog_session_end(void) {
    if (!on) return;
    taskENTER_CRITICAL(&mx);
    tlog_serial_reset(&tl);
    taskEXIT_CRITICAL(&mx);
    session_end = true;
}

/* the Dreamcast switched off (the cable's link.mode offline) for at least ms */
static bool dc_off_for(uint32_t ms) {
    static int64_t since;
    char ci[512]; link_cable_info(ci, sizeof ci);
    bool off = link_is_up() && strstr(ci, "link.mode offline");
    int64_t now = esp_timer_get_time();
    if (!off) { since = 0; return false; }
    if (!since) since = now;
    return now - since >= (int64_t)ms * 1000;
}

/* one record copied out (data at most TL_SNAP bytes) */
static bool next_rec(tl_cur_t *c, tl_rec_t *r, uint8_t *data, uint64_t now) {
    taskENTER_CRITICAL(&mx);
    uint32_t before = c->idx;
    bool ok = ring && tlog_next(&tl, c, r, data, TL_SNAP, now);
    if (ok && c == &sd_cur && r->idx != before) sd_lost += r->idx - before;
    taskEXIT_CRITICAL(&mx);
    return ok;
}

/* wall clock minus uptime: record times are uptime, files get real times when the clock is set */
static uint64_t epoch_offset(void) {
    struct timeval tv; gettimeofday(&tv, NULL);
    uint64_t wall = (uint64_t)tv.tv_sec * 1000000u + (uint64_t)tv.tv_usec, up = (uint64_t)esp_timer_get_time();
    return tv.tv_sec > 1600000000 && wall > up ? wall - up : 0;
}

static size_t app_head(uint8_t *b) {
    char app[64]; snprintf(app, sizeof app, "DC-PicoLink ESP32 %s", esp_app_get_description()->version);
    return tlog_pcapng_head(b, app);
}

/* ---- pcapng in pieces: the file's start, then whole blocks while they fit ---- */
typedef struct { tl_cur_t *cur; bool head; uint64_t off, now; uint8_t rec[TL_SNAP]; uint8_t blk[TL_SNAP + 64]; uint32_t n; } fill_t;
static size_t fill_pcapng(uint8_t *b, size_t cap, void *ctx) {
    fill_t *f = ctx;
    size_t k = 0;
    if (f->head) { k = app_head(b); f->head = false; }
    for (;;) {
        if (cap - k < TL_SNAP + 64) break;
        tl_cur_t keep = *f->cur;
        tl_rec_t r;
        if (!next_rec(f->cur, &r, f->rec, f->now)) break;
        r.t_us += f->off;
        size_t bl = tlog_pcapng_epb(f->blk, &r, f->rec);
        if (bl > cap - k) { *f->cur = keep; break; }
        memcpy(b + k, f->blk, bl); k += bl; f->n++;
    }
    return k;
}

/* ---- to the SD card (this module's task) ---- */
static void sd_save(const char *why) {
    if (!ring) return;
    fill_t *f = malloc(sizeof *f);
    if (!f) return;
    bool first = !log_no;
    if (first) {
        nvs_handle_t h; uint32_t no = 0;
        if (nvs_open("dcl", NVS_READWRITE, &h) == ESP_OK) { nvs_get_u32(h, "tl_no", &no); no = no % 9999 + 1; nvs_set_u32(h, "tl_no", no); nvs_commit(h); nvs_close(h); }
        log_no = no ? no : 1;
    }
    char name[24]; snprintf(name, sizeof name, "TRAF%04lu.PCAPNG", (unsigned long)log_no);
    *f = (fill_t){ .cur = &sd_cur, .head = first, .off = epoch_offset(), .now = (uint64_t)esp_timer_get_time() };
    uint32_t lost0 = sd_lost, wn = 0; bool more = false;
    saving = true;
    const char *e = sdfs_save(SD_FOLDER, name, !first, fill_pcapng, f, &wn, &more);
    saving = false;
    sd_last_us = esp_timer_get_time();
    if (e) {
        if (first && !wn) log_no = 0;                       /* no file yet: the next try starts one */
        if (strcmp(sd_err, e)) say_line("traffic log: not saved to the SD card (%s); trying again later", e);
        snprintf(sd_err, sizeof sd_err, "%s", e);
        sd_fail_us = sd_last_us;
    } else {
        sd_err[0] = 0; sd_saves++; sd_saved += f->n;
        if (first) say_line("traffic log: saving to the SD card as /" SD_FOLDER "/%s (%s)", name, why);
        if (sd_lost != lost0) say_line("traffic log: %lu records went before they reached the card (the log filled faster than it could be saved)",
                                       (unsigned long)(sd_lost - lost0));
        if (more) session_end = true;                       /* the Dreamcast had asked: the rest in its next pause */
    }
    free(f);
}

static void task(void *a) {
    (void)a;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (!on || !to_sd) { session_end = false; continue; }
        int64_t now = esp_timer_get_time();
        if (sd_fail_us && now - sd_fail_us < SD_RETRY_US && !save_now) continue;
        uint32_t newer; bool any;                          /* bytes not on the card yet */
        taskENTER_CRITICAL(&mx);
        bool in_ring = (int32_t)(sd_cur.idx - tl.first) > 0 && sd_cur.pos_ok && sd_cur.pos >= tl.head;
        newer = (uint32_t)(tl.tail - (in_ring ? sd_cur.pos : tl.head));
        any = tl.next != sd_cur.idx;
        taskEXIT_CRITICAL(&mx);
        if (!any) { session_end = save_now = false; continue; }
        const char *why = NULL;
        bool off = dc_off_for(5000);
        if (save_now) why = "asked on the page";
        else if (off && (session_end || newer > 0)) why = "the Dreamcast is switched off";
        else if (now - dc_sd_seen_us() > SD_QUIET_US &&
                 (session_end || newer > ring_cap / 2 || now - sd_last_us > SD_EVERY_US))
            why = session_end ? "a call or session ended" : newer > ring_cap / 2 ? "the log is half full" : "every minute";
        if (!why) continue;
        session_end = save_now = false;
        sd_save(why);
    }
}

void tracelog_start(void) { xTaskCreate(task, "tracelog", 4096, NULL, 2, NULL); }

/* ---- the page ---- */
static size_t state_json(char *o, size_t cap) {
    uint32_t n, first, next, used, gone, frames, bad;
    taskENTER_CRITICAL(&mx);
    n = tl.next - tl.first; first = tl.first; next = tl.next; used = (uint32_t)(tl.tail - tl.head);
    gone = tl.evicted; frames = tl.frames; bad = tl.fcs_bad;
    taskEXIT_CRITICAL(&mx);
    char file[32] = "";
    if (log_no) snprintf(file, sizeof file, "/" SD_FOLDER "/TRAF%04lu.PCAPNG", (unsigned long)log_no);
    char err[90]; size_t j = 0;
    for (const char *s = sd_err; *s && j + 2 < sizeof err; s++) err[j++] = (*s == '"' || *s == '\\') ? '\'' : *s;
    err[j] = 0;
    return (size_t)snprintf(o, cap,
        ",\"on\":%s,\"raw\":%s,\"sd\":%s,\"gen\":%lu,\"n\":%lu,\"first\":%lu,\"next\":%lu,\"kb\":%lu,\"cap\":%lu,\"gone\":%lu,"
        "\"frames\":%lu,\"fcs_bad\":%lu,\"file\":\"%s\",\"saved\":%lu,\"sd_lost\":%lu,\"sd_err\":\"%s\"}",
        on ? "true" : "false", raw ? "true" : "false", to_sd ? "true" : "false", (unsigned long)gen, (unsigned long)n,
        (unsigned long)first, (unsigned long)next, (unsigned long)(used >> 10), (unsigned long)(ring_cap >> 10), (unsigned long)gone,
        (unsigned long)frames, (unsigned long)bad, file, (unsigned long)sd_saved, (unsigned long)sd_lost, err);
}

/* GET /api/tlog?since=N&gen=G: the lines of the records from N on (at most 80), and the state */
static esp_err_t get_lines(httpd_req_t *r) {
    char q[64], v[16];
    uint32_t since = 0, g = 0;
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) {
        if (httpd_query_key_value(q, "since", v, sizeof v) == ESP_OK) since = (uint32_t)strtoul(v, NULL, 10);
        if (httpd_query_key_value(q, "gen", v, sizeof v) == ESP_OK) g = (uint32_t)strtoul(v, NULL, 10);
    }
    if (g != gen) since = 0;
    const size_t cap = 16384;
    char *o = malloc(cap); uint8_t *d = malloc(TL_SNAP);
    if (!o || !d) { free(o); free(d); httpd_resp_send_500(r); return ESP_FAIL; }
    size_t k = (size_t)snprintf(o, cap, "{\"lines\":[");
    static tl_cur_t page_cur;                  /* where the page's last poll stopped: no walk through the ring */
    static uint32_t page_gen;
    tl_cur_t c = { .idx = since };
    if (page_gen == gen && page_cur.idx == since) c = page_cur;
    tl_rec_t rec;
    char line[200];
    int lines = 0;
    uint32_t want = since;
    uint64_t now = (uint64_t)esp_timer_get_time();
    while (lines < 80 && k + 2 * sizeof line + 600 < cap && next_rec(&c, &rec, d, now)) {
        if (since && rec.idx != want && lines == 0)
            k += (size_t)snprintf(o + k, cap - k, "\"(%lu records went before the page showed them)\",", (unsigned long)(rec.idx - want));
        want = rec.idx + 1;
        tlog_line(&rec, d, 0, line, sizeof line);
        o[k++] = '"';
        for (const char *s = line; *s && k + 8 < cap; s++) {
            if (*s == '"' || *s == '\\') { o[k++] = '\\'; o[k++] = *s; }
            else if ((unsigned char)*s < 32) k += (size_t)snprintf(o + k, cap - k, "\\u%04x", *s);
            else o[k++] = *s;
        }
        o[k++] = '"'; o[k++] = ',';
        lines++;
    }
    if (lines) k--;
    if (lines) { page_cur = c; page_gen = gen; }
    k += (size_t)snprintf(o + k, cap - k, "],\"upto\":%lu", (unsigned long)(lines ? want : since));
    k += state_json(o + k, cap - k);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_send(r, o, (ssize_t)k);
    free(o); free(d);
    return ESP_OK;
}

/* GET /api/tlog.pcapng: everything in the ring as a file */
static esp_err_t get_file(httpd_req_t *r) {
    if (!ring) { httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, "the traffic log is off"); return ESP_FAIL; }
    fill_t *f = malloc(sizeof *f);
    uint8_t *b = malloc(8192);
    if (!f || !b) { free(f); free(b); httpd_resp_send_500(r); return ESP_FAIL; }
    tl_cur_t c = { 0 };
    *f = (fill_t){ .cur = &c, .head = true, .off = epoch_offset(), .now = 0 };
    char cd[96];
    snprintf(cd, sizeof cd, "attachment; filename=\"dc-picolink-traffic-%lus.pcapng\"", (unsigned long)(esp_timer_get_time() / 1000000));
    httpd_resp_set_type(r, "application/octet-stream");
    httpd_resp_set_hdr(r, "Content-Disposition", cd);
    uint32_t end;
    taskENTER_CRITICAL(&mx); end = tl.next; taskEXIT_CRITICAL(&mx);
    size_t k;
    esp_err_t x = ESP_OK;
    while ((int32_t)(c.idx - end) < 0 && (k = fill_pcapng(b, 8192, f)) > 0)     /* what is there now, not what keeps coming */
        if ((x = httpd_resp_send_chunk(r, (const char *)b, (ssize_t)k)) != ESP_OK) break;
    if (x == ESP_OK && f->head) x = httpd_resp_send_chunk(r, (const char *)b, (ssize_t)app_head(b));
    if (x == ESP_OK) httpd_resp_send_chunk(r, NULL, 0);
    free(f); free(b);
    return x;
}

/* POST /api/tlog: on=0|1 raw=0|1 sd=0|1 clear=1 save=1 */
static esp_err_t post(httpd_req_t *r) {
    char b[96] = "", v[4];
    int n = httpd_req_recv(r, b, sizeof b - 1);
    if (n > 0) b[n] = 0;
    if (httpd_query_key_value(b, "raw", v, sizeof v) == ESP_OK && (v[0] == '1') != raw) {
        raw = v[0] == '1'; save_u8("tl_raw", raw);
        taskENTER_CRITICAL(&mx); tl.raw = raw; taskEXIT_CRITICAL(&mx);
    }
    if (httpd_query_key_value(b, "sd", v, sizeof v) == ESP_OK && (v[0] == '1') != to_sd) {
        to_sd = v[0] == '1'; save_u8("tl_sd", to_sd);
        if (to_sd) { sd_fail_us = 0; sd_err[0] = 0; }
    }
    if (httpd_query_key_value(b, "on", v, sizeof v) == ESP_OK && (v[0] == '1') != on) {
        set_on(v[0] == '1'); save_u8("tl_on", on);
        say_line(on ? "traffic log: on (%lu KB in memory)" : "traffic log: off", (unsigned long)(ring_cap >> 10));
    }
    if (httpd_query_key_value(b, "clear", v, sizeof v) == ESP_OK && v[0] == '1' && on) {
        for (int i = 0; i < 300 && saving; i++) vTaskDelay(pdMS_TO_TICKS(100));   /* a save under way ends first */
        taskENTER_CRITICAL(&mx); uint8_t *keep = ring; uint32_t cp = ring_cap; bool rw = raw;
        tlog_init(&tl, keep, cp); tl.raw = rw; taskEXIT_CRITICAL(&mx);
        sd_cur = (tl_cur_t){ 0 }; log_no = 0; sd_saved = sd_lost = 0; gen++;
    }
    if (httpd_query_key_value(b, "save", v, sizeof v) == ESP_OK && v[0] == '1') { sd_fail_us = 0; save_now = true; }
    httpd_resp_sendstr(r, "ok");
    return ESP_OK;
}

void tracelog_register(void *h) {
    static const httpd_uri_t u[] = {
        { .uri = "/api/tlog", .method = HTTP_GET, .handler = get_lines },
        { .uri = "/api/tlog.pcapng", .method = HTTP_GET, .handler = get_file },
        { .uri = "/api/tlog", .method = HTTP_POST, .handler = post },
    };
    for (size_t i = 0; i < sizeof u / sizeof u[0]; i++) web_reg(h, &u[i]);
}
