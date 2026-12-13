/*
 * Online update from GitHub (update_model.h): the page's Update window shows what runs and what
 * GitHub offers, and one button updates both boards: the ESP32 first (its spare app slot, as an
 * upload on the page: settings kept, the old one back if the new one does not start), then, after
 * its restart, the cable over the link (cablefw.c: the stack's pins, no button).
 *   Where to look: releases (default) or the newest test build (CI's ci-binaries branch).
 *   Notice: optional; a check 1 minute after the start and every 6 hours, the page shows a note
 *   when the offered version is not the one running (until "not now" for that version).
 * Nothing is ever installed without the button.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_http_client.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "nvs.h"
#include "update_model.h"
#include "app.h"

#define UA            "DC-PicoLink"
#define CHECK_EVERY_US (6LL * 3600 * 1000000)
#define FIRST_CHECK_US (60LL * 1000000)
#define JSON_MAX      (96 * 1024)

static upd_offer_t offer;
static bool have;
static int64_t checked_us;
static char err[300], busy[200], seen[48];
static volatile bool running;
static volatile int ch;                       /* 0 releases, 1 test builds */
static volatile bool notify;
static TaskHandle_t task_h;
enum { REQ_CHECK = 1, REQ_GO = 2 };

static void nvs_str(const char *k, const char *v) {
    nvs_handle_t h;
    if (nvs_open("dcl", NVS_READWRITE, &h) == ESP_OK) { if (v) nvs_set_str(h, k, v); else nvs_erase_key(h, k); nvs_commit(h); nvs_close(h); }
}
static void nvs_u8(const char *k, uint8_t v) {
    nvs_handle_t h;
    if (nvs_open("dcl", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, k, v); nvs_commit(h); nvs_close(h); }
}

static const char *esp_ver(void) { return esp_app_get_description()->version; }
static void cable_ver(char *out, size_t cap) {
    char ci[512]; link_cable_info(ci, sizeof ci);
    out[0] = 0;
    const char *v = link_is_up() ? strstr(ci, "hello.version ") : NULL;
    if (!v) return;
    v += 14;
    size_t k = 0;
    while (v[k] && v[k] != '\n' && k + 1 < cap) { out[k] = v[k]; k++; }
    out[k] = 0;
}
static void set_busy(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_busy(const char *fmt, ...) {
    va_list a; va_start(a, fmt); vsnprintf(busy, sizeof busy, fmt, a); va_end(a);
}

/* ---- downloads: whole into a buffer (answers, the .uf2), or streamed (the ESP32 image) ---- */
typedef struct { uint8_t *b; size_t n, cap; bool over; void (*sink)(const uint8_t *, size_t); int64_t want; } dl_t;
static dl_t dl;
static esp_err_t dl_ev(esp_http_client_event_t *e) {
    if (e->event_id != HTTP_EVENT_ON_DATA || esp_http_client_get_status_code(e->client) != 200) return ESP_OK;   /* redirects' bodies */
    if (!dl.n && !dl.want) dl.want = esp_http_client_get_content_length(e->client);
    if (dl.sink) { dl.sink(e->data, (size_t)e->data_len); dl.n += (size_t)e->data_len; return ESP_OK; }
    if (dl.n + (size_t)e->data_len > dl.cap) { dl.over = true; return ESP_OK; }
    memcpy(dl.b + dl.n, e->data, (size_t)e->data_len); dl.n += (size_t)e->data_len;
    return ESP_OK;
}
/* -2: the server said 200 but the transfer broke off (the body is incomplete). Before 0.5.0.5 that
   counted as a whole file: an ESP32 download cut before its app part (0x20000) said "no app in the
   file" (owner, 2026-12-13). get_err: why. */
static esp_err_t get_err;
static int get(const char *url, int timeout_ms) {
    esp_err_t e = ESP_OK;
    int code = https_req(url, dl_ev, timeout_ms, UA, NULL, &e);
    get_err = e;
    if (e != ESP_OK) code = code == 200 ? -2 : code ? code : -1;
    /* esp_http_client says ESP_OK also when the connection ends before Content-Length (a TLS
       record it could not take, 2026-12-13): short is broken off too */
    else if (code == 200 && dl.want > 0 && (int64_t)dl.n < dl.want) { code = -2; get_err = ESP_ERR_INVALID_SIZE; }
    return code;
}

/* ---- what GitHub offers ---- */
static void check(void) {
    char *j = ext_alloc(JSON_MAX + 1);
    if (!j) { snprintf(err, sizeof err, "no memory for the answer"); return; }
    dl = (dl_t){ .b = (uint8_t *)j, .cap = JSON_MAX };
    int c = ch;
    set_busy("asking GitHub...");
    int code = get(c ? UPD_TEST_URL : UPD_RELEASE_URL, 15000);
    busy[0] = 0;
    checked_us = esp_timer_get_time();
    upd_offer_t o;
    const char *why = NULL;
    if (code == 404 && !c) why = "no release on GitHub yet";
    else if (code != 200) { snprintf(err, sizeof err, code < 0 ? "GitHub did not answer (no Internet?)" : "GitHub answered %d", code); free(j); return; }
    else if (dl.over) why = "the answer was too long";
    else { j[dl.n] = 0; why = c ? upd_parse_test(j, dl.n, &o) : upd_parse_release(j, dl.n, &o); }
    free(j);
    if (why) { snprintf(err, sizeof err, "%s", why); have = false; return; }
    err[0] = 0;
    bool news = !have || strcmp(o.ver, offer.ver);
    offer = o; have = true;
    char cv[48]; cable_ver(cv, sizeof cv);
    if (news && upd_needed(&offer, esp_ver(), cv))
        say_line("update: %s %s is on GitHub (this box: ESP32 %s, cable %s)", c ? "test build" : "release", offer.ver, esp_ver(), cv[0] ? cv : "not answering");
}

/* ---- the ESP32 image into the spare slot (the merged file: its app part from 0x20000) ---- */
static struct { esp_ota_handle_t h; const esp_partition_t *to; bool begun, bad; size_t off, skip; char why[80]; } ota;
static void ota_sink(const uint8_t *p, size_t n) {
    if (ota.bad) return;
    size_t off = ota.off; ota.off += n;
    leds_update_mark();
    if (off == 0) {
        uint32_t m = n >= 36 ? (uint32_t)p[32] | p[33] << 8 | p[34] << 16 | (uint32_t)p[35] << 24 : 0;
        if (!n || p[0] != 0xE9) { ota.bad = true; snprintf(ota.why, sizeof ota.why, "not an ESP32 image"); return; }
        ota.skip = m == 0xABCD5432u ? 0 : 0x20000;
    }
    if (off + n <= ota.skip) return;
    size_t from = off < ota.skip ? ota.skip - off : 0;
    if (!ota.begun) {
        if (p[from] != 0xE9) { ota.bad = true; snprintf(ota.why, sizeof ota.why, "no app in the file"); return; }
        if (esp_ota_begin(ota.to, OTA_WITH_SEQUENTIAL_WRITES, &ota.h) != ESP_OK) { ota.bad = true; snprintf(ota.why, sizeof ota.why, "could not start writing"); return; }
        ota.begun = true;
    }
    if (esp_ota_write(ota.h, p + from, n - from) != ESP_OK) { ota.bad = true; snprintf(ota.why, sizeof ota.why, "write failed (file too big?)"); }
    if ((ota.off >> 18) != (off >> 18)) set_busy("ESP32: %u KB downloaded...", (unsigned)(ota.off >> 10));
}

static bool cab_ok;
static void cable_sink(const uint8_t *p, size_t n) {
    if (cab_ok) cab_ok = cablefw_feed(p, n, dl.n == 0);
}

static bool update_esp(void) {
    memset(&ota, 0, sizeof ota);
    ota.to = esp_ota_get_next_update_partition(NULL);
    if (!ota.to) { snprintf(err, sizeof err, "this flash layout has no second app slot: flash the .bin over USB once"); return false; }
    const char *why = NULL;
    char whyb[120];
    for (int t = 1; t <= 3; t++) {                    /* a download that breaks off is tried again (3 times) */
        say_line("update: downloading the ESP32 firmware %s%s", offer.ver, t > 1 ? " (again)" : "");
        set_busy("ESP32: downloading %s...", offer.ver);
        memset(&ota, 0, sizeof ota);
        ota.to = esp_ota_get_next_update_partition(NULL);
        dl = (dl_t){ .sink = ota_sink };
        int code = get(offer.esp_url, 120000);
        if (code == 200 && !ota.bad && ota.begun) { why = NULL; break; }
        if (ota.begun) esp_ota_abort(ota.h);
        if (ota.bad) { why = ota.why; break; }      /* a wrong file: no second try */
        if (code == 200) why = "no app in the file";
        else {
            snprintf(whyb, sizeof whyb, "the download %s after %u KB (%s)", code == -2 ? "broke off" : "failed",
                     (unsigned)(dl.n >> 10), code > 0 ? "HTTP error" : get_err == ESP_ERR_INVALID_SIZE ? "the connection ended early" : esp_err_to_name(get_err));
            why = whyb;
        }
        say_line("update: ESP32: %s%s", why, t < 3 ? "; trying again in 5 s" : "");
        if (t < 3) vTaskDelay(pdMS_TO_TICKS(5000));
    }
    if (!why && esp_ota_end(ota.h) != ESP_OK) why = "the image did not check out (damaged, or not for this board)";
    if (!why && esp_ota_set_boot_partition(ota.to) != ESP_OK) why = "could not switch to it";
    busy[0] = 0;
    if (why) { snprintf(err, sizeof err, "ESP32: %.100s; still on %.40s", why, esp_ver()); say_line("update: %s", err); return false; }
    return true;
}

/* ---- the cable over the link (after the ESP32, or alone) ---- */
static void update_cable(const char *ver, const char *url) {
    char cv[48];
    for (int i = 0; i < 90 && !cablefw_link_ok(); i++) { set_busy("cable: waiting for it to answer..."); vTaskDelay(pdMS_TO_TICKS(1000)); }
    cable_ver(cv, sizeof cv);
    if (!cablefw_link_ok()) {
        snprintf(err, sizeof err, cv[0] ? "the cable runs %.40s, which cannot be updated over the link yet: update it by hand once (BOOTSEL)" : "the cable does not answer; update it later from this window", cv);
        say_line("update: %s", err); busy[0] = 0; return;
    }
    if (!strcmp(cv, ver)) { busy[0] = 0; return; }
    /* the download goes straight into cablefw's image (no copy of the whole .uf2 first: with the
       traffic log's 1 MB and the rest, 600 KB more was too much: "no memory for the image") */
    /* right after the ESP32 restarted into the new version, Wi-Fi (or the wired uplink) is often
       not up yet: the cable's download failed every first time and worked when started again by
       hand (field reports 2026-12-11/12). Wait for the Internet, and try the download 3 times. */
    for (int i = 0; i < 90 && !inet_up(); i++) { set_busy("cable: waiting for the Internet..."); vTaskDelay(pdMS_TO_TICKS(1000)); }
    int code = -1;
    for (int t = 1; ; t++) {
        say_line("update: downloading the cable firmware %s%s", ver, t > 1 ? " (again)" : "");
        set_busy("cable: downloading %s...", ver);
        cab_ok = true;
        dl = (dl_t){ .sink = cable_sink };
        code = get(url, 60000);
        if (code == 200 && dl.n && cab_ok) break;
        const char *m = cablefw_end(false);
        if (!cab_ok || t == 3) {                          /* a bad file is not tried again */
            if (cab_ok) snprintf(err, sizeof err, "cable: the download failed (%d), 3 tries", code); else snprintf(err, sizeof err, "%.250s", m);
            say_line("update: %s", err);
            busy[0] = 0; return;
        }
        say_line("update: the cable firmware download failed (%d, %s); trying again in 5 s", code, inet_up() ? "Internet up" : "no Internet");
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
    set_busy("cable: writing %u KB over the link (keep the power on)...", (unsigned)(dl.n >> 10));
    const char *m = cablefw_end(true);
    cable_ver(cv, sizeof cv);
    if (strcmp(cv, ver)) snprintf(err, sizeof err, "%.250s", m);
    else err[0] = 0;
    busy[0] = 0;
}

static void task(void *a) {
    (void)a;
    /* after the ESP32 restarted into a new version: the cable's turn */
    char pend[48] = "", purl[240] = "";
    { nvs_handle_t h; size_t n1 = sizeof pend, n2 = sizeof purl;
      if (nvs_open("dcl", NVS_READONLY, &h) == ESP_OK) { nvs_get_str(h, "upd_cver", pend, &n1); nvs_get_str(h, "upd_curl", purl, &n2); nvs_close(h); } }
    if (pend[0]) {
        nvs_str("upd_cver", NULL); nvs_str("upd_curl", NULL);      /* once: a failing cable never loops */
        running = true;
        if (strcmp(esp_ver(), pend)) {
            snprintf(err, sizeof err, "the ESP32 did not start the new version (%s runs): the cable was left as it is", esp_ver());
            say_line("update: %s", err);
        } else {
            set_busy("cable: next (the ESP32 is on %s)", pend);
            vTaskDelay(pdMS_TO_TICKS(5000));
            update_cable(pend, purl);
            char cv[48]; cable_ver(cv, sizeof cv);
            if (!strcmp(cv, pend)) say_line("update: both boards run %s", pend);
        }
        running = false;
    }
    int64_t next = esp_timer_get_time() + FIRST_CHECK_US;
    for (;;) {
        uint32_t req = 0;
        int64_t wait = next - esp_timer_get_time();
        xTaskNotifyWait(0, UINT32_MAX, &req, wait > 0 ? pdMS_TO_TICKS(wait / 1000) + 1 : 1);
        if (!req && esp_timer_get_time() >= next) {
            next = esp_timer_get_time() + CHECK_EVERY_US;
            if (notify && inet_up()) check();
            continue;
        }
        if (req & REQ_CHECK) { running = true; check(); running = false; }
        if (req & REQ_GO) {
            running = true;
            err[0] = 0;
            check();
            char cv[48]; cable_ver(cv, sizeof cv);
            int need = have ? upd_needed(&offer, esp_ver(), cv) : 0;
            if (have && !need) { set_busy("both boards already run %s", offer.ver); vTaskDelay(pdMS_TO_TICKS(3000)); busy[0] = 0; }
            else if (need & 1) {
                if (update_esp()) {
                    nvs_str("upd_cver", offer.ver); nvs_str("upd_curl", offer.cable_url);
                    say_line("update: the ESP32 restarts into %s; the cable follows", offer.ver);
                    set_busy("the ESP32 restarts into %s; the cable follows (reload the page in a minute)", offer.ver);
                    vTaskDelay(pdMS_TO_TICKS(1500));
                    esp_restart();
                }
            } else if (need & 2) update_cable(offer.ver, offer.cable_url);
            running = false;
        }
    }
}

void update_init(void) {
    nvs_handle_t h; uint8_t c = 0, n = 1; size_t sl = sizeof seen;
    if (nvs_open("dcl", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "upd_ch", &c); nvs_get_u8(h, "upd_note", &n); nvs_get_str(h, "upd_seen", seen, &sl);
        nvs_close(h);
    }
    ch = c ? 1 : 0; notify = n;
    xTaskCreate(task, "update", 8192, NULL, 3, &task_h);
}

bool update_busy(void) { return running; }

/* POST /api/upd: ch=release|test notify=0|1 check=1 go=1 seen=<version> */
void update_post(const char *body) {
    char v[48];
    if (httpd_query_key_value(body, "ch", v, sizeof v) == ESP_OK) {
        int c = !strcmp(v, "test");
        if (c != ch) { ch = c; nvs_u8("upd_ch", (uint8_t)c); have = false; err[0] = 0; xTaskNotify(task_h, REQ_CHECK, eSetBits); }
    }
    if (httpd_query_key_value(body, "notify", v, sizeof v) == ESP_OK) { notify = v[0] == '1'; nvs_u8("upd_note", notify); }
    if (httpd_query_key_value(body, "seen", v, sizeof v) == ESP_OK) { snprintf(seen, sizeof seen, "%s", v); nvs_str("upd_seen", seen); }
    if (httpd_query_key_value(body, "check", v, sizeof v) == ESP_OK && !running) xTaskNotify(task_h, REQ_CHECK, eSetBits);
    if (httpd_query_key_value(body, "go", v, sizeof v) == ESP_OK && !running) { running = true; xTaskNotify(task_h, REQ_GO, eSetBits); }
}

static size_t jesc(char *o, size_t cap, const char *s) {
    size_t k = 0;
    for (; *s && k + 2 < cap; s++) { char c = *s; if (c == '"' || c == '\\') c = '\''; if ((unsigned char)c < 32) c = ' '; o[k++] = c; }
    o[k] = 0;
    return k;
}

size_t update_info_json(char *out, size_t cap) {
    char cv[48], e1[310], b1[210], lv[50], dt[26], br[34];
    cable_ver(cv, sizeof cv);
    jesc(e1, sizeof e1, err); jesc(b1, sizeof b1, busy);
    jesc(lv, sizeof lv, have ? offer.ver : ""); jesc(dt, sizeof dt, have ? offer.date : ""); jesc(br, sizeof br, have ? offer.branch : "");
    int need = have ? upd_needed(&offer, esp_ver(), cv) : 0;
    return (size_t)snprintf(out, cap,
        "{\"ch\":\"%s\",\"notify\":%s,\"esp\":\"%s\",\"cable\":\"%s\",\"latest\":\"%s\",\"date\":\"%s\",\"from\":\"%s\",\"need\":%d,"
        "\"checked\":%ld,\"seen\":\"%s\",\"busy\":\"%s\",\"err\":\"%s\",\"running\":%s}",
        ch ? "test" : "release", notify ? "true" : "false", esp_ver(), cv, lv, dt, br, need,
        checked_us ? (long)((esp_timer_get_time() - checked_us) / 1000000) : -1L, seen, b1, e1, running ? "true" : "false");
}
