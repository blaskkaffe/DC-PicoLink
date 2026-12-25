/* The virtual SD card: with no card in the cable's slot, openMenu's Serial VMU finds one all the same. Its folder
 * (/sd/OPENMENU: settings, SAVES/<game>/SLOTn.VMU, LASTDISC.TXT) lives in this box's flash, in the save store of
 * cloudsave.c, with the last versions of every file; the cable asks for blocks (vcardlink_model.h) and
 * vcard_model.h makes a FAT16 card up around the files.
 *
 * What the Dreamcast writes stays in PSRAM until it left the card alone for COMMIT_IDLE_US; then the changed files
 * go to flash, never while the Dreamcast is online (dc_session_busy: the store refuses). Off until switched on on
 * the page; the memory (about 300 KB of PSRAM, 220 KB more for the moment of a commit) and the task are only there while it is on. The task's stack is
 * internal: it reads and writes flash.
 */
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/message_buffer.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "nvs.h"
#include "esp_random.h"
#include "playing_model.h"
#include "app.h"
#include "link_model.h"
#define VC_ALLOC(n)  ext_alloc(n)
#define VC_FREE(p)   heap_caps_free(p)
#define VC_FILEMAX   (128u * 1024u)
#include "vcard_model.h"
static bool reply(const void *p, size_t n) {
    for (int i = 0; i < 5; i++) { if (link_send(LINK_CH_SD, p, n)) return true; link_wait_room(5); }
    return false;
}
#define VCL_REPLY(p, n) reply((p), (n))
static bool put_waiting(vc_t *c);
#define VCL_ON_START(c) put_waiting(c)
#include "vcardlink_model.h"

#define OVERLAY         352u                 /* blocks the Dreamcast wrote, held until they are in flash */
#define COMMIT_IDLE_US  3000000LL
#define ROOT            "OPENMENU"

static vc_t *v;                              /* PSRAM; under vlk */
static SemaphoreHandle_t vlk;
static MessageBufferHandle_t mb;
static TaskHandle_t task;
static volatile bool on, up;
static volatile int64_t last_use_us, last_write_us;
static char err[130];
static uint32_t n_read, n_written, n_full;
/* the files, by the model's id */
#define FILES 400
static char (*fpath)[VC_PATH];
static int nfile;
static int hash_of = -1; static uint64_t *hh; static uint32_t nhh;   /* the block list of the file read last */
static volatile bool hh_old;                 /* a newer version of it came from the cloud while the Dreamcast may be reading it */

static bool p_read(void *c, uint32_t id, uint32_t off, uint8_t *b, uint32_t n);
bool vcard_up(void) { return up; }

/* what is on it, for the page: looked at every 5 s by the card's own task (its files are in flash) */
static play_t play; static char play_t1[48]; static int slots;
static void look(void) {                                  /* under vlk */
    int k = 0;
    for (int i = 1; i < v->nnode; i++) if (!v->node[i].dir && v->node[i].kept) {
        char p[VC_PATH]; vc__path(v, i, p, sizeof p);
        char *s = strrchr(p, '/');
        if (s && play_is_slot(s + 1)) k++;
    }
    slots = k;
    if (dc_is_off()) { play_off(&play, n_written); play_t1[0] = 0; return; }
    uint8_t b[512]; int l = vc__node_by_path(v, "OPENMENU/LASTDISC.TXT");
    size_t n = l > 0 && v->node[l].kept && v->node[l].size <= 32 && p_read(NULL, v->node[l].id, 0, b, 512) ? v->node[l].size : 0;
    if (!play_file(&play, (const char *)b, n, n_written)) { play_t1[0] = 0; return; }
    char tp[VC_PATH], t[48] = ""; snprintf(tp, sizeof tp, "OPENMENU/SAVES/%s/TITLE.TXT", play.serial);
    l = vc__node_by_path(v, tp);
    if (l > 0 && v->node[l].kept && p_read(NULL, v->node[l].id, 0, b, 512)) play_title(t, sizeof t, (const char *)b, v->node[l].size < 512 ? v->node[l].size : 512);
    strlcpy(play_t1, t[0] ? t : play.serial, sizeof play_t1);
}
void vcard_info(int *k, char *title, size_t cap, int *slot) {
    *k = up ? slots : 0; *slot = play.slot;
    strlcpy(title, up ? play_t1 : "", cap);
}
size_t vcard_info_json(char *out, size_t cap) {
    return (size_t)snprintf(out, cap, "{\"on\":%s,\"up\":%s,\"images\":%d,\"reads\":%lu,\"writes\":%lu,\"unsaved\":%s,\"kept\":%lu,\"refused\":%lu,\"err\":\"%s\"}",
                            on ? "true" : "false", up ? "true" : "false", up ? slots : 0, (unsigned long)n_read, (unsigned long)n_written,
                            vcard_unsaved() ? "true" : "false", up ? (unsigned long)v->stored : 0ul, up ? (unsigned long)v->refused : 0ul, err);
}
bool vcard_in_use(void) { return up && last_use_us && esp_timer_get_time() - last_use_us < 5000000; }

/* files from the cloud the card does not show yet: a mounted card must not change, so they are put in when
   the Dreamcast starts it anew. A new image of the same size only changes what the blocks hold. Under vlk. */
#define WAITING 64
typedef struct { char path[VC_PATH]; uint32_t size; } wait_t;
static wait_t *waiting; static int nwaiting;

static int file_id(const char *path) {
    for (int i = 0; i < nfile; i++) if (!strcasecmp(fpath[i], path)) return i;
    if (nfile == FILES) return -1;
    snprintf(fpath[nfile], VC_PATH, "%s", path);
    return nfile++;
}
static bool p_list(void *c, int i, char *path, size_t cap, uint32_t *size, uint32_t *id) {
    (void)c;
    if (!vstore_list(i, path, cap, size)) return false;
    int f = file_id(path);
    if (f < 0) return false;
    *id = (uint32_t)f;
    return true;
}
static bool p_read(void *c, uint32_t id, uint32_t off, uint8_t *b, uint32_t n) {
    (void)c;
    if (id >= (uint32_t)nfile) return false;
    if (hash_of != (int)id) { hash_of = -1; if (vstore_hashes(fpath[id], hh, &nhh)) return false; hash_of = (int)id; }
    uint8_t blk[512];                                     /* the model asks block by block, on block borders */
    if (off / 512 >= nhh || !vstore_block(hh[off / 512], blk)) return false;
    memcpy(b, blk, n < 512 ? n : 512);
    return true;
}
static void serve(void);
static void p_idle(void *c) { (void)c; serve(); }
static bool p_store(void *c, const char *path, const uint8_t *d, uint32_t n, uint32_t *id, uint32_t *size) {
    (void)c;
    int f = file_id(path);
    if (f < 0) return false;
    int r = vstore_put(path, d, n, serve);
    hash_of = -1;
    if (r) { if (n) snprintf(err, sizeof err, "%.60s not kept (%s)", path, r == -2 ? "the flash is full" : r == -1 ? "the Dreamcast is online, or a flash error" : "the name is too long"); return false; }
    *id = (uint32_t)f; *size = n; err[0] = 0;
    return true;
}
static bool p_remove(void *c, const char *path) { (void)c; hash_of = -1; return vstore_del(path, serve) == 0; }
/* openMenu's folder: SAVES, settings, LASTDISC */
static bool p_accept(void *c, const char *path) { (void)c; return !strncasecmp(path, ROOT "/", sizeof ROOT); }

static bool put_waiting(vc_t *c) {
    int n = nwaiting; nwaiting = 0;
    for (int i = 0; i < n; i++) { int f = file_id(waiting[i].path); if (f >= 0) vc_add(c, waiting[i].path, waiting[i].size, (uint32_t)f); }
    return n > 0;
}
/* a file from the cloud: into the store, and on the card. False = not now: the Dreamcast uses the card, or wrote
   something that is not kept yet */
bool vcard_put(const char *path, const uint8_t *d, uint32_t n) {
    xSemaphoreTake(vlk, portMAX_DELAY);
    bool ok = !(up && (vcard_in_use() || v->writes_since_commit || nwaiting == WAITING));
    xSemaphoreGive(vlk);                                  /* not held over the flash write (up to 2 s): the Dreamcast may start now */
    if (!ok || vstore_put(path, d, n, NULL)) return false;
    xSemaphoreTake(vlk, portMAX_DELAY);
    if (up) {
        /* a file it reads just now goes on in the version it began with (kept for four more) */
        if (vcard_in_use()) hh_old = true; else hash_of = -1;
        int i = vc__node_by_path(v, path);
        if (i <= 0 || v->node[i].size != n) {
            int k = 0; while (k < nwaiting && strcasecmp(waiting[k].path, path)) k++;
            if (k < WAITING) { snprintf(waiting[k].path, VC_PATH, "%s", path); waiting[k].size = n; }
            if (k < WAITING && k == nwaiting) nwaiting++;
        }
    }
    xSemaphoreGive(vlk);
    return ok;
}
/* the Dreamcast wrote something that is not in the store yet */
bool vcard_unsaved(void) { return up && v->writes_since_commit; }

static int64_t again_us;                                  /* after a failed commit: not before this */
static void commit(void) {
    uint32_t s0 = v->stored, r0 = v->removed, f0 = v->refused;
    int64_t t0 = esp_timer_get_time();
    int k = vc_commit(v);
    if (k == VC_AGAIN) return;                            /* the Dreamcast wrote meanwhile: when it is quiet again */
    if (k > 0) say_line("Virtual SD card: %lu files kept, %lu deleted (%d ms)", (unsigned long)(v->stored - s0), (unsigned long)(v->removed - r0), (int)((esp_timer_get_time() - t0) / 1000));
    else if (k == VC_FULL) snprintf(err, sizeof err, "more than %d files and folders on the card", VC_NODES - 1);
    else if (k < 0) snprintf(err, sizeof err, "no memory to keep what the Dreamcast wrote; trying again");
    /* not kept (no memory, the flash full or not writable now): still unsaved, again in a while, said once */
    static bool said;
    bool bad = k < 0 || v->refused != f0;
    if (bad) { v->writes_since_commit = 1; again_us = esp_timer_get_time() + 15000000; }
    if (bad && !said) say_line("Virtual SD card: a save is NOT kept yet: %s (PSRAM %u KB free, largest block %u KB); trying again every 15 s", err,
                               (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024), (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
    said = bad;
}
static uint32_t card_id;                                  /* this layout of the card (vcardlink_model.h) */
static void offer(bool yes) {
    uint8_t m[10] = { 'V', yes };
    vcl__p32(m + 2, VC_BLOCKS); vcl__p32(m + 6, card_id);
    link_send(LINK_CH_SD, m, sizeof m);
}
static int64_t t_offer;
static void offer_now_and_then(void) { int64_t now = esp_timer_get_time(); if (now - t_offer > 1000000) { t_offer = now; offer(true); } }
/* one request from the cable; -2: a written block has no room (not answered: the cable sends it again) */
static int request(const uint8_t *b, size_t n) {
    int r = vcl_box_rx(v, b, n);
    last_use_us = esp_timer_get_time();
    if (r == 'w') { n_written++; last_write_us = last_use_us; }
    else if (r == 'r') n_read++;
    return r;
}
/* the Dreamcast's requests in the middle of a commit, called after every flash erase (vlk is held, by this task).
   The card is as the Dreamcast left it until the commit's last step, which is not done if it wrote meanwhile. */
static uint8_t *nb;
static void serve(void) {
    size_t n;
    if (on) offer_now_and_then();                        /* switched off meanwhile: the cable must not take it again */
    while (nb && (n = xMessageBufferReceive(mb, nb, 600, 0)) > 0) (void)request(nb, n);
}
static bool open_card(void) {
    if (!vstore_open(err, sizeof err)) return false;
    if (!v) v = ext_alloc(sizeof *v);
    if (!fpath) fpath = ext_alloc(FILES * VC_PATH);
    if (!hh) hh = ext_alloc(256 * sizeof *hh);
    if (!mb) mb = xMessageBufferCreateWithCaps(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!waiting) waiting = ext_alloc(WAITING * sizeof *waiting);
    if (!nb) nb = ext_alloc(600);
    if (!v || !fpath || !hh || !mb || !waiting || !nb) { snprintf(err, sizeof err, "out of memory"); return false; }
    nfile = 0; hash_of = -1; hh_old = false; nwaiting = 0;
    card_id = esp_random() | 1;
    vc_prov_t p = { NULL, p_list, p_read, p_store, p_remove, p_accept, p_idle };
    if (!vc_init(v, &p, OVERLAY)) { vc_free(v); snprintf(err, sizeof err, "out of memory"); return false; }
    err[0] = 0;
    return true;
}
static void vcard_task(void *arg) {
    (void)arg;
    static uint8_t *b;
    if (!b) b = ext_alloc(600);
    int64_t t_look = 0;
again:
    while (on && b) {
        if (!up) {
            xSemaphoreTake(vlk, portMAX_DELAY);
            up = !dc_session_busy() && open_card();
            int files = nfile;
            xSemaphoreGive(vlk);
            static char said_e[sizeof err];                    /* once for each reason */
            if (!up && !dc_session_busy() && err[0] && strcmp(err, said_e)) { say_line("Virtual SD card: FAULT: it did not start: %s", err); strlcpy(said_e, err, sizeof said_e); }
            if (!up) { vTaskDelay(pdMS_TO_TICKS(5000)); continue; }
            said_e[0] = 0;
            say_line("Virtual SD card: on, %d files; the Dreamcast sees it when no card is in the slot", files);
        }
        int64_t now = esp_timer_get_time();
        offer_now_and_then();
        size_t n = xMessageBufferReceive(mb, b, 600, pdMS_TO_TICKS(250));
        xSemaphoreTake(vlk, portMAX_DELAY);
        if (n) {
            if (hh_old && now - last_use_us > 5000000) { hh_old = false; hash_of = -1; }
            if (request(b, n) == -2) { n_full++; if (now > again_us) commit(); (void)request(b, n); }   /* no room: what is whole goes to flash first */
        } else if (v->writes_since_commit && vstore_may_write() && now - last_use_us > COMMIT_IDLE_US && now > again_us) commit();
        else if (now - t_look > 5000000 && now - last_use_us > 1000000) {   /* never while the Dreamcast reads */
            static uint32_t said_bad;
            if (v->bad_reads != said_bad) { said_bad = v->bad_reads; say_line("Virtual SD card: FAULT: %lu reads of a file failed (its blocks in flash cannot be read); the Dreamcast got an error", (unsigned long)said_bad); }
            t_look = now; look();
        }
        xSemaphoreGive(vlk);
    }
    offer(false);
    xSemaphoreTake(vlk, portMAX_DELAY);
    if (up) {
        for (int i = 0; i < 3 && v->writes_since_commit; i++) { again_us = 0; commit(); }
        if (v->writes_since_commit) say_line("Virtual SD card: FAULT: switched off with something of the Dreamcast's not kept (%s)", err);
        up = false; vc_free(v);
        say_line("Virtual SD card: off");
    }
    bool more = on && b;                                  /* switched on again meanwhile */
    if (!more) task = NULL;
    xSemaphoreGive(vlk);
    if (more) goto again;
    vTaskDelete(NULL);
}
/* from the link's receive task: never waits; a lost request is repeated by the cable */
bool vcard_from_cable(const uint8_t *p, size_t n) {
    if (!n || (p[0] != 'r' && p[0] != 'w' && p[0] != 'i')) return false;
    if (up && mb && n <= 600) xMessageBufferSend(mb, p, n, 0);
    return true;
}
static const char *start(void) {
    xSemaphoreTake(vlk, portMAX_DELAY);
    bool there = task != NULL;
    if (!there && xTaskCreate(vcard_task, "vcard", 10240, NULL, 5, &task) != pdPASS) task = NULL;
    bool ok = task != NULL;
    xSemaphoreGive(vlk);
    return ok ? NULL : "no memory for the task";
}

static void title_of(uint32_t id, uint32_t size, char *o, size_t cap) {
    uint8_t b[512]; size_t n = size < cap - 1 ? size : cap - 1;
    o[0] = 0;
    if (!n || !p_read(NULL, id, 0, b, 512)) return;
    for (size_t i = 0; i < n; i++) o[i] = b[i] < 32 || b[i] == '"' || b[i] == '\\' || b[i] > 126 ? ' ' : (char)b[i];
    o[n] = 0;
}

/* ---- the page: GET /api/vcard (state and files), GET ?get=<path> (one file), POST ?on=0|1 ---- */
static esp_err_t get_vcard(httpd_req_t *r) {
    char q[200], path[VC_PATH];
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK && httpd_query_key_value(q, "get", path, sizeof path) == ESP_OK) {
        { char *o = path, *c = path; for (; *c; c++) if (*c == '%' && c[1] && c[2]) { char x[3] = { c[1], c[2], 0 }; *o++ = (char)strtol(x, NULL, 16); c += 2; } else *o++ = *c; *o = 0; }
        uint8_t *d = NULL; uint32_t size = 0; bool ok = false;
        xSemaphoreTake(vlk, portMAX_DELAY);
        int i = up ? vc__node_by_path(v, path) : -1;
        if (i > 0 && !v->node[i].dir && v->node[i].kept && v->node[i].size <= VC_FILEMAX && (d = ext_alloc(VC_FILEMAX + 512))) {
            size = v->node[i].size; ok = true;
            for (uint32_t o = 0; o < size && ok; o += 512) ok = p_read(NULL, v->node[i].id, o, d + o, 512);
        }
        xSemaphoreGive(vlk);
        if (!ok) { free(d); httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, "no such file on the virtual card"); return ESP_FAIL; }
        char cd[120]; const char *nm = strrchr(path, '/');
        snprintf(cd, sizeof cd, "attachment; filename=\"%.60s\"", nm ? nm + 1 : path);
        httpd_resp_set_type(r, "application/octet-stream");
        httpd_resp_set_hdr(r, "Content-Disposition", cd);
        httpd_resp_send(r, (const char *)d, (ssize_t)size);
        free(d);
        return ESP_OK;
    }
    char t[VC_PATH + 260];
    httpd_resp_set_type(r, "application/json");
    snprintf(t, sizeof t, "{\"on\":%s,\"up\":%s,\"err\":\"%s\",\"unsaved\":%lu,\"read\":%lu,\"written\":%lu,\"files\":[", on ? "true" : "false", up ? "true" : "false", err,
             (unsigned long)(up ? v->writes_since_commit : 0), (unsigned long)n_read, (unsigned long)n_written);
    httpd_resp_sendstr_chunk(r, t);
    bool first = true;
    for (int i = 1; ; i++) {
        t[0] = 0;
        xSemaphoreTake(vlk, portMAX_DELAY);
        bool more = up && i < v->nnode;
        if (more && !v->node[i].dir && v->node[i].kept) {
            char p[VC_PATH]; vc__path(v, i, p, sizeof p);
            for (char *c = p; *c; c++) if (*c == '"' || *c == '\\' || (unsigned char)*c < 32) *c = '_';
            /* a Serial VMU image: the game's title from the file next to it, and whether the cloud has it */
            char ti[64] = ""; int c = vstore_cloud(p);
            if (c >= 0) {
                char *s = strrchr(p, '/'); char tp[VC_PATH]; snprintf(tp, sizeof tp, "%.*s/TITLE.TXT", (int)(s - p), p);
                int k = vc__node_by_path(v, tp);
                if (k > 0 && v->node[k].kept) title_of(v->node[k].id, v->node[k].size, ti, sizeof ti);
            }
            snprintf(t, sizeof t, "%s{\"p\":\"%s\",\"n\":%lu,\"c\":%d,\"t\":\"%s\"}", first ? "" : ",", p, (unsigned long)v->node[i].size, c, ti);
            first = false;
        }
        xSemaphoreGive(vlk);
        if (!more) break;
        if (t[0]) httpd_resp_sendstr_chunk(r, t);
    }
    httpd_resp_sendstr_chunk(r, "]}");
    return httpd_resp_sendstr_chunk(r, NULL);
}
static esp_err_t post_vcard(httpd_req_t *r) {
    char q[32], a[4]; const char *msg = "ok";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK && httpd_query_key_value(q, "on", a, sizeof a) == ESP_OK) {
        on = a[0] == '1';
        nvs_handle_t h;
        if (nvs_open("vcard", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "on", on); nvs_commit(h); nvs_close(h); }
        if (on) { const char *e = start(); if (e) msg = e; }
    }
    httpd_resp_sendstr(r, msg);
    return ESP_OK;
}
void vcard_register(void *h) {
    static const httpd_uri_t u[] = {
        { .uri = "/api/vcard", .method = HTTP_GET, .handler = get_vcard },
        { .uri = "/api/vcard", .method = HTTP_POST, .handler = post_vcard },
    };
    for (size_t i = 0; i < sizeof u / sizeof u[0]; i++) web_reg((httpd_handle_t)h, &u[i]);
}
void vcard_start(void) {
    vlk = xSemaphoreCreateMutex();
    nvs_handle_t h; uint8_t x = 0;
    if (nvs_open("vcard", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "on", &x); nvs_close(h); }
    on = x;
    if (on) start();
}
