/* Save backups: VMU saves kept in the ESP32's flash (compressed, deduplicated: savestore_model.h)
 * and copied to a cloud service: WebDAV (Nextcloud, a NAS, ...) or Google Drive (cloudsync_model.h).
 *
 * IN TESTING, secondary to everything else: off until switched on on the page; nothing here runs
 * while the Dreamcast is in a call or network session (a flash erase stops the caches for tens of
 * milliseconds, a TLS upload takes RAM and CPU): the store refuses writes then, the sync waits.
 *
 * Flash: the free end of the 4 MB chip, 0x320000..0x3FFFFF (896 KB), partition "vmusave". A box
 * whose partition table is older (updated over the page, which does not write the table) gets
 * it registered at run time at the same place.
 *
 * Saves get here from the page for now (a .DCI, or .VMS + .VMI); openMenu's VMU backups come later.
 *
 * Sync only on changes: a save changed here goes up within LOCAL_POLL; the cloud is asked every
 * CLOUD_POLL what changed (WebDAV: the save folders' ETag/time in one PROPFIND; Google: Drive's
 * changes list), and only those saves are compared. Everything is compared at start, on "Sync
 * now", every FULL_EVERY, and when the service cannot tell what changed.
 */
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/time.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_partition.h"
#include "esp_flash.h"
#include "esp_http_server.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "nvs.h"
#include "app.h"
static void *ps_realloc(void *p, size_t n) {          /* the store's index: PSRAM (small blocks would go to internal RAM) */
    void *q = heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return q ? q : realloc(p, n);
}
#define SS_REALLOC ps_realloc
#define SS_FREE heap_caps_free
#include "savestore_model.h"
#include "vmufile_model.h"
#include "cloudsync_model.h"
#include "svmucloud_model.h"

#define STORE_OFF   0x320000u
#define STORE_SIZE  0x0E0000u
#define STORE_SUB   0x41
#define LOCAL_POLL_US (30LL * 1000000)
#define CLOUD_POLL_US (2LL * 60 * 1000000)
#define FULL_EVERY_US (6LL * 3600 * 1000000)
#define BLIND_EVERY_US (15LL * 60 * 1000000)   /* a WebDAV server without folder ETags/times: compare all this often */
#define FILE_MAX    (SS_MAX_BLOCKS * SS_BLK + VF_DIRENT)

enum { SVC_OFF = 0, SVC_DAV = 1, SVC_GOOGLE = 2 };

static const esp_partition_t *part;
static ss_t *st;                         /* PSRAM */
static SemaphoreHandle_t lk;             /* the store and the settings */
static TaskHandle_t task;
static bool on, mounted;
static int svc;
static char d_url[160], d_user[64], d_pass[64];
static char g_id[128], g_sec[64], g_ref[512];
static char box_id[24];
static char state_txt[96];               /* what the sync does / did, for the page */
static char last_err[160];
static int64_t last_sync_us;
static volatile bool sync_now;
static bool err_net;                                     /* last_err says the cloud did not answer: gone at its next answer */
static int64_t last_cloud_us, last_full_us;
#define NDIRTY 64
static char (*dirty)[SS_KEY]; static int ndirty;        /* saves changed here since they were last synced (PSRAM; under lk) */
typedef struct { char name[SS_KEY]; uint32_t sig; } snap_t;
#define NKEYS 256
#define NSNAP 256
static snap_t *snap; static int nsnap; static bool snap_have;   /* WebDAV: the save folders' signatures at the last poll */
static char g_ptok[64];                                  /* Google: the changes list's page token */
static uint32_t n_up, n_down, n_conflict;
static uint8_t *fbuf, *fbuf2;            /* FILE_MAX each, PSRAM; only there during a sync (fbuf2: not for the virtual card's files) */

/* Google sign-in */
static gd_device_t gdev;
static bool g_signing;
static int64_t g_dev_until, g_next_poll;
static gd_token_t *gtok;                 /* PSRAM */
static int64_t g_tok_until;
static char g_root[64];                  /* the id of "DC-PicoLink saves" */

/* the sync base per key: the CRC both sides had after the last sync (NVS blob "bases") */
#define NBASE 256
typedef struct { char key[SS_KEY]; uint32_t crc; } base_t;
static base_t *bases; static int nbases;

static bool busy(void) { return dc_session_busy(); }
static void rename_cards(void);

/* ---------- flash ---------- */
static bool f_read(void *c, uint32_t off, void *b, size_t n) { (void)c; return esp_partition_read(part, off, b, n) == ESP_OK; }
static bool f_prog(void *c, uint32_t off, const void *b, size_t n) { (void)c; return esp_partition_write(part, off, b, n) == ESP_OK; }
static bool f_erase(void *c, uint32_t off) { (void)c; return esp_partition_erase_range(part, off, SS_SECTOR) == ESP_OK; }

/* A put or a delete takes up to 2 s of flash erasing, and the Dreamcast's reads of the virtual SD card need lk: a
   writer holds wlk (one at a time) and lets lk go after every erase (ss_flash_t.idle), when the store is readable.
   vcard.c's task answers the Dreamcast itself there (wr_idle: KallistiOS gives a read less than 0.1 s, a write 0.5). */
static SemaphoreHandle_t wlk;
static TaskHandle_t wr_task; static void (*wr_idle)(void);
static void f_idle(void *c) {
    (void)c;
    if (wr_task != xTaskGetCurrentTaskHandle()) return;       /* mounting, renaming: lk stays held */
    xSemaphoreGive(lk);
    if (wr_idle) wr_idle(); else vTaskDelay(1);
    xSemaphoreTake(lk, portMAX_DELAY);
}
static void wr_begin(void (*idle)(void)) {
    if (!idle) xSemaphoreTake(wlk, portMAX_DELAY);
    else while (xSemaphoreTake(wlk, pdMS_TO_TICKS(10)) != pdTRUE) idle();
    xSemaphoreTake(lk, portMAX_DELAY);
    wr_idle = idle; wr_task = xTaskGetCurrentTaskHandle();
}
static void wr_end(void) { wr_task = NULL; wr_idle = NULL; xSemaphoreGive(lk); xSemaphoreGive(wlk); }

static bool store_open(void) {
    if (mounted) return true;
    part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, STORE_SUB, "vmusave");
    if (!part) {
        uint32_t fs = 0;
        if (esp_flash_get_size(NULL, &fs) != ESP_OK || fs < STORE_OFF + STORE_SIZE) { snprintf(last_err, sizeof last_err, "the flash is too small (%lu KB)", (unsigned long)(fs >> 10)); return false; }
        if (esp_partition_register_external(NULL, STORE_OFF, STORE_SIZE, "vmusave", ESP_PARTITION_TYPE_DATA, STORE_SUB, &part) != ESP_OK) {
            snprintf(last_err, sizeof last_err, "the flash area for saves is taken"); return false;
        }
    }
    if (!st) st = ext_alloc(sizeof *st);
    if (!gtok) gtok = ext_alloc(sizeof *gtok);
    if (!st || !gtok) { snprintf(last_err, sizeof last_err, "out of memory"); return false; }
    ss_flash_t f = { NULL, f_read, f_prog, f_erase, (uint32_t)part->size, f_idle };
    st->keep = SS_KEEP;
    int r = ss_mount(st, &f);
    if (r != SS_OK) { snprintf(last_err, sizeof last_err, "the save store did not open (%d)", r); return false; }
    mounted = true;
    if (!busy()) rename_cards();
    ss_stats_t x; ss_stats(st, &x);
    say_line("Save backups: %lu saves of %lu games in flash (%lu of %lu KB)", (unsigned long)x.saves, (unsigned long)x.keys,
             (unsigned long)(x.live >> 10), (unsigned long)(x.cap >> 10));
    return true;
}

static uint32_t now_unix(void) { struct timeval tv; gettimeofday(&tv, NULL); return tv.tv_sec > 1600000000 ? (uint32_t)tv.tv_sec : 0; }

/* ---------- settings ---------- */
static void nv_str(nvs_handle_t h, const char *k, char *out, size_t cap) { size_t n = cap; if (nvs_get_str(h, k, out, &n) != ESP_OK) out[0] = 0; }
static void load_settings(void) {
    nvs_handle_t h;
    if (nvs_open("csave", NVS_READONLY, &h) != ESP_OK) return;
    uint8_t a = 0, b = 0;
    nvs_get_u8(h, "on", &a); nvs_get_u8(h, "svc", &b);
    on = a; svc = b;
    nv_str(h, "dav_url", d_url, sizeof d_url); nv_str(h, "dav_user", d_user, sizeof d_user); nv_str(h, "dav_pass", d_pass, sizeof d_pass);
    nv_str(h, "g_id", g_id, sizeof g_id); nv_str(h, "g_sec", g_sec, sizeof g_sec); nv_str(h, "g_ref", g_ref, sizeof g_ref);
    size_t n = NBASE * sizeof(base_t);
    if (bases && nvs_get_blob(h, "bases", bases, &n) == ESP_OK) nbases = (int)(n / sizeof(base_t)); else nbases = 0;
    nvs_close(h);
}
static void save_str(const char *k, const char *v) {
    nvs_handle_t h;
    if (nvs_open("csave", NVS_READWRITE, &h) == ESP_OK) { nvs_set_str(h, k, v); nvs_commit(h); nvs_close(h); }
}
static void save_u8(const char *k, uint8_t v) {
    nvs_handle_t h;
    if (nvs_open("csave", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, k, v); nvs_commit(h); nvs_close(h); }
}
static void save_bases(void) {
    nvs_handle_t h;
    if (nvs_open("csave", NVS_READWRITE, &h) == ESP_OK) { nvs_set_blob(h, "bases", bases, (size_t)nbases * sizeof(base_t)); nvs_commit(h); nvs_close(h); }
}
static cs_side_t base_get(const char *key) {
    for (int i = 0; i < nbases; i++) if (!strncmp(bases[i].key, key, SS_KEY)) return (cs_side_t){ true, bases[i].crc };
    return (cs_side_t){ false, 0 };
}
static void base_set(const char *key, uint32_t crc) {
    int i = 0;
    for (; i < nbases; i++) if (!strncmp(bases[i].key, key, SS_KEY)) break;
    if (i == nbases) { if (nbases == NBASE) { memmove(bases, bases + 1, (NBASE - 1) * sizeof(base_t)); nbases--; } i = nbases++; }
    else if (bases[i].crc == crc) return;
    memset(bases[i].key, 0, SS_KEY); cs_cpy(bases[i].key, SS_KEY, key); bases[i].crc = crc;
    save_bases();
}

/* ---------- HTTP ---------- */
typedef struct { const char *name, *value; } hdr_t;
/* one request; the body is up to three pieces (multipart); the answer goes to out (cap bytes).
   Returns the HTTP status, or -1 when there was no answer. */
static int http(esp_http_client_method_t m, const char *url, const hdr_t *hd, int nh,
                const void *b1, size_t n1, const void *b2, size_t n2, const void *b3, size_t n3,
                uint8_t *out, size_t cap, size_t *got) {
    esp_http_client_config_t c = { .url = url, .timeout_ms = 20000, .crt_bundle_attach = esp_crt_bundle_attach,
                                   .buffer_size = 2048, .buffer_size_tx = 4096, .method = m, .disable_auto_redirect = false };
    if (got) *got = 0;
    tls_lock();
    esp_http_client_handle_t h = esp_http_client_init(&c);
    int code = -1;
    if (h) {
        for (int i = 0; i < nh; i++) esp_http_client_set_header(h, hd[i].name, hd[i].value);
        size_t total = n1 + n2 + n3;
        if (esp_http_client_open(h, (int)total) == ESP_OK) {
            bool ok = true;
            const void *ps[3] = { b1, b2, b3 }; size_t ns[3] = { n1, n2, n3 };
            for (int i = 0; i < 3 && ok; i++) {
                size_t w = 0;
                while (w < ns[i]) { int k = esp_http_client_write(h, (const char *)ps[i] + w, (int)(ns[i] - w)); if (k <= 0) { ok = false; break; } w += (size_t)k; }
            }
            if (ok && esp_http_client_fetch_headers(h) >= 0) {
                code = esp_http_client_get_status_code(h);
                size_t o = 0;
                for (;;) {
                    char tmp[512];
                    int k = esp_http_client_read(h, out && o < cap ? (char *)out + o : tmp, out && o < cap ? (int)(cap - o) : (int)sizeof tmp);
                    if (k <= 0) break;
                    if (out && o < cap) o += (size_t)k;
                }
                if (got) *got = o;
            }
            esp_http_client_close(h);
        }
        esp_http_client_cleanup(h);
    }
    tls_unlock();
    return code;
}

/* ---------- the services ----------
   be_get / be_put work on one file in the folder of a key (key NULL: the top folder);
   be_list lists the key folders. Codes are HTTP statuses; -1 = no answer. */
static uint8_t *lbuf;                    /* answers to list requests (PSRAM, LBUF) */
#define LBUF 32768
static char *bearer;                     /* "Bearer <token>" (PSRAM) */

static const char *res_of(const char *key, char *r9) { vf_res(key, r9); return r9; }

/* -- WebDAV -- */
static char auth_hdr[200];
static void dav_auth(void) {
    char up[130]; snprintf(up, sizeof up, "%s:%s", d_user, d_pass);
    char b[180]; cs_b64((const uint8_t *)up, strlen(up), b, sizeof b);
    snprintf(auth_hdr, sizeof auth_hdr, "Basic %s", b);
}
static int dav_req(esp_http_client_method_t m, const char *key, const char *name, bool dir, const void *body, size_t n,
                   const char *ctype, uint8_t *out, size_t cap, size_t *got) {
    const char *parts[3] = { CS_ROOT, key, name };
    int np = key ? (name ? 3 : 2) : 1;
    char url[400];
    if (!dav_url(d_url, parts, np, dir, url, sizeof url)) return -1;
    hdr_t h[3] = { { "Authorization", auth_hdr }, { "Content-Type", ctype ? ctype : "application/octet-stream" }, { "Depth", "1" } };
    int nh = m == HTTP_METHOD_PROPFIND ? 3 : (body ? 2 : 1);
    return http(m, url, h, nh, body, n, NULL, 0, NULL, 0, out, cap, got);
}
static int dav_get(const char *key, const char *name, uint8_t *out, size_t cap, size_t *got) {
    return dav_req(HTTP_METHOD_GET, key, name, false, NULL, 0, NULL, out, cap, got);
}
static int dav_put(const char *key, const char *name, const void *d, size_t n, const char *mime) {
    int c = dav_req(HTTP_METHOD_PUT, key, name, false, d, n, mime, NULL, 0, NULL);
    if (c == 404 || c == 409) {                          /* the folders are not there yet */
        dav_req(HTTP_METHOD_MKCOL, NULL, NULL, true, NULL, 0, NULL, NULL, 0, NULL);
        dav_req(HTTP_METHOD_MKCOL, key, NULL, true, NULL, 0, NULL, NULL, 0, NULL);
        c = dav_req(HTTP_METHOD_PUT, key, name, false, d, n, mime, NULL, 0, NULL);
    }
    return c;
}
/* the save folders, with what tells each one changed (dav_sig; 0: the server does not say) */
static int dav_list(char (*names)[SS_KEY], uint32_t *sigs, int max) {
    size_t got = 0;
    int c = dav_req(HTTP_METHOD_PROPFIND, NULL, NULL, true, DAV_PROPFIND_BODY, strlen(DAV_PROPFIND_BODY), "application/xml; charset=utf-8", lbuf, LBUF - 1, &got);
    if (c == 404) return 0;
    if (c != 207) return -c;
    /* the folder's own path, to skip its entry */
    const char *parts[1] = { CS_ROOT };
    char url[400], path[400];
    dav_url(d_url, parts, 1, false, url, sizeof url);
    const char *p = strstr(url, "://"); p = p ? strchr(p + 3, '/') : NULL;
    cs_urldec(p ? p : "/", strlen(p ? p : "/"), path, sizeof path);
    dav_entry_t *ent = ext_alloc(NSNAP * sizeof *ent);
    if (!ent) return -1;
    int k = dav_parse_propfind((const char *)lbuf, got, path, ent, NSNAP), n = 0;
    for (int i = 0; i < k && n < max; i++) if (ent[i].dir) { if (sigs) sigs[n] = dav_sig(&ent[i]); cs_cpy(names[n++], SS_KEY, ent[i].name); }
    free(ent);
    return n;
}
/* the save folders that changed since the last poll; -2: cannot tell (compare all) */
static int dav_changes(char (*out)[SS_KEY], int max) {
    char (*nm)[SS_KEY] = ext_alloc(NSNAP * SS_KEY);
    uint32_t *sg = ext_alloc(NSNAP * sizeof *sg);
    int n = nm && sg ? dav_list(nm, sg, NSNAP) : -1, k = 0;
    if (n >= 0) {
        bool blind = n > 0;
        for (int i = 0; i < n; i++) if (sg[i]) blind = false;
        if (blind || !snap_have) k = -2;
        else for (int i = 0; i < n && k < max; i++) {
            bool same = false;
            for (int j = 0; j < nsnap; j++) if (!strcmp(snap[j].name, nm[i])) { same = snap[j].sig == sg[i]; break; }
            if (!same) cs_cpy(out[k++], SS_KEY, nm[i]);
        }
        nsnap = n < NSNAP ? n : NSNAP;
        for (int i = 0; i < nsnap; i++) { cs_cpy(snap[i].name, SS_KEY, nm[i]); snap[i].sig = sg[i]; }
        snap_have = !blind;
    } else k = n;
    free(nm); free(sg);
    return k;
}

/* -- Google Drive -- */
static int g_token(void) {
    int64_t now = esp_timer_get_time();
    if (gtok->access[0] && now < g_tok_until) return 0;
    if (!g_ref[0]) return -1;
    char body[1200];
    if (!gd_body_refresh(g_id, g_sec, g_ref, body, sizeof body)) return -1;
    hdr_t h[] = { { "Content-Type", "application/x-www-form-urlencoded" } };
    size_t got = 0;
    int c = http(HTTP_METHOD_POST, GD_TOKEN_URL, h, 1, body, strlen(body), NULL, 0, NULL, 0, lbuf, LBUF - 1, &got);
    strcpy(gtok->refresh, g_ref);
    int r = gd_parse_token((const char *)lbuf, got, gtok);
    if (c != 200 || r != GD_TOK_OK) {
        if (!strcmp(gtok->error, "invalid_grant"))      /* a client still "in testing" keeps a sign-in 7 days */
            snprintf(last_err, sizeof last_err, "Google: the sign-in ran out: sign in again (a client in testing keeps it 7 days; publish it to keep it)");
        else snprintf(last_err, sizeof last_err, "Google: the sign-in was refused (%d %.40s): sign in again", c, gtok->error);
        return -1;
    }
    g_tok_until = now + (int64_t)(gtok->expires - 60) * 1000000;
    snprintf(bearer, 2100, "Bearer %s", gtok->access);
    return 0;
}
static bool g_id_in(const uint8_t *j, size_t n, char *id, size_t cap) { return cs_json_str((const char *)j, (const char *)j + n, "id", id, cap); }
static int g_find(const char *parent, const char *name, bool folder, char *id, size_t cap) {
    char url[900];
    if (!gd_url_find(parent, name, folder, url, sizeof url)) return -1;
    hdr_t h[] = { { "Authorization", bearer } };
    size_t got = 0;
    int c = http(HTTP_METHOD_GET, url, h, 1, NULL, 0, NULL, 0, NULL, 0, lbuf, LBUF - 1, &got);
    if (c != 200) return c;
    return gd_first_id((const char *)lbuf, got, id, cap) ? 200 : 404;
}
static int g_mkdir(const char *parent, const char *name, char *id, size_t cap) {
    char js[256]; gd_json_folder(parent, name, js, sizeof js);
    hdr_t h[] = { { "Authorization", bearer }, { "Content-Type", "application/json; charset=UTF-8" } };
    size_t got = 0;
    int c = http(HTTP_METHOD_POST, GD_FILES_URL "?fields=id", h, 2, js, strlen(js), NULL, 0, NULL, 0, lbuf, LBUF - 1, &got);
    return c == 200 && g_id_in(lbuf, got, id, cap) ? 200 : (c > 0 ? c : -1);
}
static int g_root_id(bool create) {
    if (g_root[0]) return 200;
    int c = g_find("root", CS_ROOT, true, g_root, sizeof g_root);
    if (c == 404 && create) c = g_mkdir("root", CS_ROOT, g_root, sizeof g_root);
    if (c != 200) g_root[0] = 0;
    return c;
}
#define GDIRS 32
typedef struct { char key[SS_KEY], id[64]; } gdir_t;
static gdir_t *gdir; static int gdir_n;                     /* PSRAM */
static int g_dir(const char *key, bool create, char *id) {
    for (int i = 0; i < gdir_n; i++) if (!strcmp(gdir[i].key, key)) { strcpy(id, gdir[i].id); return 200; }
    int c = g_root_id(create);
    if (c != 200) return c;
    c = g_find(g_root, key, true, id, 64);
    if (c == 404 && create) c = g_mkdir(g_root, key, id, 64);
    if (c == 200) {
        int i = gdir_n < GDIRS ? gdir_n++ : (int)(esp_timer_get_time() % GDIRS);
        cs_cpy(gdir[i].key, SS_KEY, key); cs_cpy(gdir[i].id, 64, id);
    }
    return c;
}
static int g_get(const char *key, const char *name, uint8_t *out, size_t cap, size_t *got) {
    if (g_token()) return -1;
    char dir[64], fid[64];
    int c = g_dir(key, false, dir);
    if (c != 200) return c;
    if ((c = g_find(dir, name, false, fid, sizeof fid)) != 200) return c;
    char url[160]; snprintf(url, sizeof url, GD_FILES_URL "/%s?alt=media", fid);
    hdr_t h[] = { { "Authorization", bearer } };
    return http(HTTP_METHOD_GET, url, h, 1, NULL, 0, NULL, 0, NULL, 0, out, cap, got);
}
static int g_put(const char *key, const char *name, const void *d, size_t n, const char *mime) {
    if (g_token()) return -1;
    char dir[64], fid[64];
    int c = g_dir(key, true, dir);
    if (c != 200) return c;
    c = g_find(dir, name, false, fid, sizeof fid);
    if (c == 200) {                                          /* there: new content */
        char url[200]; snprintf(url, sizeof url, GD_UPLOAD_URL "/%s?uploadType=media", fid);
        hdr_t h[] = { { "Authorization", bearer }, { "Content-Type", mime } };
        return http(HTTP_METHOD_PATCH, url, h, 2, d, n, NULL, 0, NULL, 0, NULL, 0, NULL);
    }
    if (c != 404) return c;
    char head[400]; size_t hn = gd_mp_head(dir, name, mime, head, sizeof head);
    const char *tail = gd_mp_tail();
    hdr_t h[] = { { "Authorization", bearer }, { "Content-Type", "multipart/related; boundary=" GD_MP_B } };
    return http(HTTP_METHOD_POST, GD_UPLOAD_URL "?uploadType=multipart&fields=id", h, 2, head, hn, d, n, tail, strlen(tail), NULL, 0, NULL);
}
static int g_list(char (*names)[SS_KEY], int max) {
    if (g_token()) return -1;
    int c = g_root_id(false);
    if (c == 404) return 0;
    if (c != 200) return -c;
    char q[200], qe[400], url[600];
    snprintf(q, sizeof q, "'%s' in parents and mimeType='" GD_FOLDER_MIME "' and trashed=false", g_root);
    cs_urlenc(q, qe, sizeof qe);
    snprintf(url, sizeof url, GD_FILES_URL "?q=%s&fields=files(name)&pageSize=200&spaces=drive", qe);
    hdr_t h[] = { { "Authorization", bearer } };
    size_t got = 0;
    c = http(HTTP_METHOD_GET, url, h, 1, NULL, 0, NULL, 0, NULL, 0, lbuf, LBUF - 1, &got);
    if (c != 200) return -c;
    const char *p = (const char *)lbuf, *e = p + got;
    int n = 0;
    while (n < max && (p = strstr(p, "\"name\"")) && p < e) {
        if (cs_json_str(p, e, "name", names[n], SS_KEY)) n++;
        p += 6;
    }
    return n;
}

/* the save folders that changed since the last poll (Drive's changes list); -2: cannot tell */
static int g_changes(char (*out)[SS_KEY], int max) {
    if (g_token()) return -1;
    hdr_t h[] = { { "Authorization", bearer } };
    size_t got = 0;
    if (!g_ptok[0]) {                                        /* the first time: where the list starts */
        int c = http(HTTP_METHOD_GET, "https://www.googleapis.com/drive/v3/changes/startPageToken", h, 1, NULL, 0, NULL, 0, NULL, 0, lbuf, LBUF - 1, &got);
        if (c != 200 || !cs_json_str((const char *)lbuf, (const char *)lbuf + got, "startPageToken", g_ptok, sizeof g_ptok)) return c > 0 ? -c : -1;
        return -2;
    }
    if (g_root_id(false) != 200) return -2;
    gd_change_t *ch = ext_alloc(100 * sizeof *ch);
    if (!ch) return -1;
    int k = 0; bool unknown = false;
    char tok[64]; cs_cpy(tok, sizeof tok, g_ptok);
    for (int page = 0; page < 10; page++) {
        char url[300];
        snprintf(url, sizeof url, "https://www.googleapis.com/drive/v3/changes?pageToken=%s&spaces=drive&pageSize=100"
                 "&fields=nextPageToken,newStartPageToken,changes(file(name,parents))", tok);
        int c = http(HTTP_METHOD_GET, url, h, 1, NULL, 0, NULL, 0, NULL, 0, lbuf, LBUF - 1, &got);
        char nx[64], ns[64];
        int n = c == 200 ? gd_parse_changes((const char *)lbuf, got, ch, 100, nx, sizeof nx, ns, sizeof ns) : -1;
        if (n < 0) { free(ch); return c > 0 ? -c : -1; }
        for (int i = 0; i < n; i++) {
            const char *key = NULL;
            if (!strcmp(ch[i].parent, g_root)) key = ch[i].name;                       /* a save folder itself */
            else for (int d = 0; d < gdir_n; d++) if (!strcmp(gdir[d].id, ch[i].parent)) key = gdir[d].key;
            if (!key) { if (ch[i].parent[0]) unknown = true; continue; }               /* a folder the box has not looked up yet */
            bool seen = false; for (int j = 0; j < k; j++) if (!strcmp(out[j], key)) seen = true;
            if (!seen && k < max) cs_cpy(out[k++], SS_KEY, key);
        }
        if (ns[0]) { cs_cpy(g_ptok, sizeof g_ptok, ns); break; }
        if (!nx[0]) break;
        cs_cpy(tok, sizeof tok, nx);
    }
    free(ch);
    return unknown ? -2 : k;
}

/* which way a save goes now, for the home card's arrow: 1 to the cloud, 2 from it (state.txt is only the comparison) */
static volatile uint8_t way; static volatile int64_t way_us;
static void go_way(const char *key, const char *name, uint8_t w) { if (key && strcmp(name, "state.txt")) { way = w; way_us = esp_timer_get_time(); } }
static int be_get(const char *key, const char *name, uint8_t *out, size_t cap, size_t *got) {
    go_way(key, name, 2);
    return svc == SVC_DAV ? dav_get(key, name, out, cap, got) : svc == SVC_GOOGLE ? g_get(key, name, out, cap, got) : -1;
}
/* the saves in the cloud, for the page: its list as it was read last, and what went up since; -1 before the first list */
static char (*ckeys)[SS_KEY]; static volatile int n_cloud = -1;
static void cloud_has(const char *key) {
    int n = n_cloud;
    if (!ckeys || n < 0 || n >= NKEYS || !key) return;
    for (int i = 0; i < n; i++) if (!strncmp(ckeys[i], key, SS_KEY)) return;
    cs_cpy(ckeys[n], SS_KEY, key); n_cloud = n + 1;
}
static int be_put(const char *key, const char *name, const void *d, size_t n, const char *mime) {
    go_way(key, name, 1);
    int r = svc == SVC_DAV ? dav_put(key, name, d, n, mime) : svc == SVC_GOOGLE ? g_put(key, name, d, n, mime) : -1;
    if (r >= 200 && r < 300 && !strcmp(name, "state.txt")) cloud_has(key);   /* written last: the save is whole */
    return r;
}
static int be_list(char (*names)[SS_KEY], int max) {
    return svc == SVC_DAV ? dav_list(names, NULL, max) : svc == SVC_GOOGLE ? g_list(names, max) : -1;
}
static int be_changes(char (*out)[SS_KEY], int max) {
    return svc == SVC_DAV ? dav_changes(out, max) : svc == SVC_GOOGLE ? g_changes(out, max) : -1;
}
static bool ok2xx(int c) { return c >= 200 && c < 300; }

/* ---------- sync ---------- */
static void vkey(const char *path, char *key);
static void mark_dirty(const char *key);
static void set_state(const char *what, const char *key) { snprintf(state_txt, sizeof state_txt, "%s %s", what, key); }

/* a dirent for a file without one (a .VMS alone) */
static void make_dirent(const char *name, uint32_t size, uint8_t *d) {
    vf_dirent_t e; memset(&e, 0, sizeof e);
    e.type = 0x33; e.blocks = (uint16_t)((size + 511) / 512);
    cs_cpy(e.name, sizeof e.name, name);
    time_t t = (time_t)now_unix(); struct tm tm;
    if (t) { gmtime_r(&t, &tm); e.year = (uint16_t)(tm.tm_year + 1900); e.month = (uint8_t)(tm.tm_mon + 1); e.day = (uint8_t)tm.tm_mday;
             e.hour = (uint8_t)tm.tm_hour; e.min = (uint8_t)tm.tm_min; e.sec = (uint8_t)tm.tm_sec; e.wday = (uint8_t)tm.tm_wday; }
    else { e.year = 1999; e.month = 9; e.day = 9; }
    vf_dirent_build(&e, d);
}

static int upload(const char *key, uint32_t ver, uint32_t time, const uint8_t *data, uint32_t size, const uint8_t *dirent) {
    vf_dirent_t e;
    if (!vf_dirent_parse(dirent, &e)) { uint8_t d[32]; make_dirent(key, size, d); vf_dirent_parse(d, &e); }
    char name[24], res[9];
    snprintf(name, sizeof name, "v%04lu.DCI", (unsigned long)ver);
    size_t dn = vf_dci_build(&e, data, size, fbuf2);
    int c = be_put(key, name, fbuf2, dn, "application/octet-stream");
    if (!ok2xx(c)) return c;
    res_of(key, res);
    snprintf(name, sizeof name, "%s.VMS", res);
    if (!ok2xx(c = be_put(key, name, data, size, "application/octet-stream"))) return c;
    uint8_t vmi[VF_VMI]; char desc[40];
    vf_desc(data, size, &e, desc, sizeof desc);
    vf_vmi_build(&e, res, desc, "DC-PicoLink", size, vmi);
    snprintf(name, sizeof name, "%s.VMI", res);
    if (!ok2xx(c = be_put(key, name, vmi, sizeof vmi, "application/octet-stream"))) return c;
    cs_state_t s = { ver, time, size, cs_crc32(data, size), "", "" };
    cs_cpy(s.box, sizeof s.box, box_id);
    char t[160]; size_t tn = cs_state_build(&s, t, sizeof t);
    return be_put(key, "state.txt", t, tn, "text/plain");          /* last: the version is there */
}

/* the cloud's newest copy of key into fbuf2: data at *data, its dirent in d */
static int download(const char *key, const cs_state_t *cs, uint8_t **data, uint32_t *size, uint8_t *d) {
    char name[24]; size_t got = 0;
    snprintf(name, sizeof name, "v%04lu.DCI", (unsigned long)cs->version);
    int c = be_get(key, name, fbuf2, FILE_MAX, &got);
    vf_dirent_t e; uint8_t *p; size_t n;
    if (c == 200 && vf_dci_parse(fbuf2, got, &e, &p, &n)) {
        if (cs->size && cs->size <= n) n = cs->size;
        vf_dirent_build(&e, d);
    } else {                                                 /* written by another tool: .VMS + .VMI */
        char res[9]; res_of(key, res);
        snprintf(name, sizeof name, "%s.VMS", res);
        if ((c = be_get(key, name, fbuf2, FILE_MAX, &got)) != 200) return c;
        p = fbuf2; n = got;
        uint8_t vmi[VF_VMI + 16]; size_t vg = 0; uint32_t vs = 0;
        snprintf(name, sizeof name, "%s.VMI", res);
        if (be_get(key, name, vmi, sizeof vmi, &vg) == 200 && vf_vmi_parse(vmi, vg, &e, &vs)) vf_dirent_build(&e, d);
        else make_dirent(key, (uint32_t)n, d);
    }
    if (cs->crc && cs_crc32(p, n) != cs->crc) return -2;    /* not what state.txt says: try again later */
    *data = p; *size = (uint32_t)n;
    return 200;
}

static bool local_put(const char *key, const uint8_t *dirent, const uint8_t *data, uint32_t size, uint32_t time) {
    if (busy()) return false;
    wr_begin(NULL);
    uint32_t v; int r = ss_put(st, key, dirent, VF_DIRENT, data, size, time, &v);
    wr_end();
    return r == SS_OK;
}

/* -- openMenu's Serial VMU images (svmucloud_model.h): the virtual SD card's files -- */
static int c_get(void *c, const char *key, const char *name, uint8_t *o, size_t cap, size_t *got) { (void)c; return be_get(key, name, o, cap, got); }
static int c_put(void *c, const char *key, const char *name, const void *d, size_t n) { (void)c; return be_put(key, name, d, n, "application/octet-stream"); }
/* a file of the card out of the store, block by block: the Dreamcast's reads get in between */
static int card_read(const char *path, uint8_t *b, size_t cap, uint32_t *size, uint32_t *ver, uint32_t *time) {
    uint64_t *hs = ext_alloc(SS_MAX_BLOCKS * sizeof *hs); char key[SS_KEY]; uint32_t nb = 0, i;
    if (!hs) return -1;
    vkey(path, key);
    xSemaphoreTake(lk, portMAX_DELAY);
    int r = !ss_newest(st, key, &i) ? 0 : ss_hashes(st, key, hs, &nb) == SS_OK && st->sv[i].size <= cap ? 1 : -1;
    if (r > 0) { *size = st->sv[i].size; *ver = st->sv[i].ver; *time = st->sv[i].time; }
    xSemaphoreGive(lk);
    uint8_t blk[SS_BLK];
    for (uint32_t k = 0; r > 0 && k < nb; k++) {
        if (!vstore_block(hs[k], blk)) { r = -1; break; }
        uint32_t o = k * SS_BLK; memcpy(b + o, blk, *size - o < SS_BLK ? *size - o : SS_BLK);
    }
    free(hs);
    return r;
}
static int c_read(void *c, const char *key, uint8_t *b, size_t cap, uint32_t *size, uint32_t *ver, uint32_t *time) {
    (void)c; char p[SC_PATH];
    return !sc_path(key, p) || vcard_unsaved() ? -1 : card_read(p, b, cap, size, ver, time);
}
static bool c_write(void *c, const char *key, const uint8_t *d, uint32_t n, uint32_t time) { (void)c; (void)time; char p[SC_PATH]; return sc_path(key, p) && vcard_put(p, d, n); }
static bool c_has(void *c, const char *key) { (void)c; xSemaphoreTake(lk, portMAX_DELAY); bool h = ss_newest(st, key, NULL) != 0; xSemaphoreGive(lk); return h; }
static bool c_play(void *c, const char *key) {
    (void)c; uint8_t b[SS_BLK]; uint32_t n = 0, v, t;
    return card_read("OPENMENU/LASTDISC.TXT", b, sizeof b, &n, &v, &t) > 0 && sc_in_play(key, (const char *)b, n);
}
static void c_tget(void *c, const char *key, char *o, size_t cap) {
    (void)c; char p[SC_PATH]; uint8_t b[SS_BLK]; uint32_t n = 0, v, t; size_t k = 0;
    sc_title_path(key, p);
    if (card_read(p, b, sizeof b, &n, &v, &t) > 0) while (k < n && k + 1 < cap && b[k] >= 32) { o[k] = (char)b[k]; k++; }
    o[k] = 0;
}
static void c_tset(void *c, const char *key, const char *title) {
    char p[SC_PATH], old[8]; c_tget(c, key, old, sizeof old);
    sc_title_path(key, p);
    if (!old[0]) vcard_put(p, (const uint8_t *)title, (uint32_t)strlen(title));
}
static cs_side_t c_bget(void *c, const char *key) { (void)c; return base_get(key); }
static void c_bset(void *c, const char *key, uint32_t crc) { (void)c; base_set(key, crc); }
static int sync_card(const char *key) {
    char p[SC_PATH]; int did;
    if (!sc_path(key, p)) return 0;                         /* somebody else's folder */
    if (vcard_in_use()) return -3;
    sc_io_t o = { NULL, c_get, c_put, c_read, c_write, c_has, c_play, c_tget, c_tset, c_bget, c_bset, box_id };
    set_state("comparing", key + 1);
    int r = sc_sync(&o, key, fbuf, FILE_MAX, &did);
    if (r) return r;
    if (did == SC_UP) n_up++;
    if (did == SC_DOWN) { n_down++; say_line("Serial VMU: %s: a newer image came from the cloud", key + 1); }
    if (did == SC_BOTH) { n_conflict++; say_line("Serial VMU: %s changed here and in the cloud; the cloud's image is kept too (another slot of the game)", key + 1); }
    return 0;
}

static int sync_key(const char *key) {
    if (key[0] == '@') return sync_card(key);
    if (strchr(key, '~')) return 0;                         /* a conflict copy stays on the box */
    uint32_t size = 0, ver = 0, time = 0; uint8_t meta[SS_META_MAX]; uint16_t ml = 0;
    xSemaphoreTake(lk, portMAX_DELAY);
    int r = ss_get(st, key, 0, fbuf, FILE_MAX, &size, meta, &ml, &ver, &time);
    xSemaphoreGive(lk);
    cs_side_t box = { r == SS_OK, r == SS_OK ? cs_crc32(fbuf, size) : 0 };
    char t[200]; size_t got = 0;
    int c = be_get(key, "state.txt", (uint8_t *)t, sizeof t - 1, &got);
    cs_state_t cs; memset(&cs, 0, sizeof cs);
    if (c == 200) { t[got] = 0; if (!cs_state_parse(t, got, &cs)) c = 404; }
    else if (c != 404) return c;
    cs_side_t cloud = { c == 200, cs.crc };
    switch (cs_decide(box, cloud, base_get(key))) {
    case CS_UPLOAD:
        set_state("uploading", key);
        if (!ok2xx(c = upload(key, ver, time, fbuf, size, meta))) return c;
        base_set(key, box.crc); n_up++;
        break;
    case CS_DOWNLOAD: {
        set_state("downloading", key);
        uint8_t *d; uint32_t n; uint8_t de[VF_DIRENT];
        if ((c = download(key, &cs, &d, &n, de)) != 200) return c;
        if (!local_put(key, de, d, n, cs.time)) return -3;
        base_set(key, cs.crc); n_down++;
        break; }
    case CS_CONFLICT: {
        set_state("changed on both sides:", key);
        uint8_t *d; uint32_t n; uint8_t de[VF_DIRENT];
        if ((c = download(key, &cs, &d, &n, de)) != 200) return c;
        char ck[SS_KEY]; snprintf(ck, sizeof ck, "%.20s~C", key);
        if (!local_put(ck, de, d, n, cs.time)) return -3;
        say_line("Save backups: %s changed here and in the cloud; the cloud's copy is kept as %s", key, ck);
        if (!ok2xx(c = upload(key, ver, time, fbuf, size, meta))) return c;
        base_set(key, box.crc); n_conflict++;
        break; }
    default:
        if (box.have) base_set(key, box.crc);
    }
    return 0;
}

/* compare these saves only; returns how many failed */
static int sync_some(char (*keys)[SS_KEY], int nk, const char *why) {
    int bad = 0, done = 0;
    bool other = false; for (int i = 0; i < nk; i++) if (keys[i][0] != '@') other = true;
    fbuf = ext_alloc(FILE_MAX); fbuf2 = other ? ext_alloc(FILE_MAX) : NULL;
    if (!fbuf || (other && !fbuf2)) { free(fbuf); free(fbuf2); fbuf = fbuf2 = NULL; snprintf(last_err, sizeof last_err, "no memory for the sync now; trying again"); last_sync_us = esp_timer_get_time(); return nk; }
    for (int i = 0; i < nk; i++) {
        if (busy() || !on || vcard_in_use()) break;                             /* the Dreamcast went online: later */
        int c = sync_key(keys[i]);
        done++;
        if (c == -3) bad++;                                   /* the Dreamcast uses the card: later, not a fault */
        else if (c) { bad++; snprintf(last_err, sizeof last_err, "%s: %d", keys[i], c); }
    }
    free(fbuf); free(fbuf2); fbuf = fbuf2 = NULL;
    if (!bad && done) last_err[0] = 0;
    if (done) snprintf(state_txt, sizeof state_txt, "%d %s checked", done, why);
    last_sync_us = esp_timer_get_time();
    return bad + (nk - done);
}

static void sync_all(void) {
    last_full_us = last_cloud_us = esp_timer_get_time();
    if (svc == SVC_DAV) dav_auth();
    if (svc == SVC_GOOGLE && g_token()) { last_sync_us = esp_timer_get_time(); return; }
    /* the change detectors start from here (their first answer: compare all, done now) */
    { char (*tmp)[SS_KEY] = ext_alloc(4 * SS_KEY); if (tmp) { be_changes(tmp, 4); free(tmp); } }
    xSemaphoreTake(lk, portMAX_DELAY); ndirty = 0; xSemaphoreGive(lk);
    /* the box's keys, then the cloud's keys the box does not have */
    char (*keys)[SS_KEY] = ext_alloc(NKEYS * SS_KEY), (*cl)[SS_KEY] = ext_alloc(NKEYS * SS_KEY);
    int nk = 0;
    if (!keys || !cl) { free(keys); free(cl); return; }
    xSemaphoreTake(lk, portMAX_DELAY);
    for (uint32_t i = 0; i < st->ns && nk < NKEYS; i++) {
        char cp[SC_PATH]; if (st->sv[i].key[0] == '@' && !sc_path(st->sv[i].key, cp)) continue;   /* the virtual SD card's: only the Serial VMU images */
        bool seen = false; for (int j = 0; j < nk; j++) if (!strncmp(keys[j], st->sv[i].key, SS_KEY)) seen = true;
        if (!seen) cs_cpy(keys[nk++], SS_KEY, st->sv[i].key);
    }
    xSemaphoreGive(lk);
    int nc = be_list(cl, NKEYS);
    if (nc >= 0) {
        if (!ckeys) ckeys = ext_alloc(NKEYS * SS_KEY);
        if (ckeys) { memcpy(ckeys, cl, (size_t)nc * SS_KEY); n_cloud = nc; }
    }
    if (nc >= 0 && err_net) { err_net = false; last_err[0] = 0; }
    if (nc < 0) { err_net = true; snprintf(last_err, sizeof last_err, "the cloud did not answer the list (%d)", -nc); last_sync_us = esp_timer_get_time(); free(keys); free(cl); return; }
    for (int i = 0; i < nc && nk < NKEYS; i++) {
        bool seen = false; for (int j = 0; j < nk; j++) if (!strcmp(keys[j], cl[i])) seen = true;
        if (!seen) cs_cpy(keys[nk++], SS_KEY, cl[i]);
    }
    if (sync_some(keys, nk, "saves (all)")) last_full_us = 0;   /* something was left: again at the next poll */
    free(keys); free(cl);
}

/* the polls: saves changed here, then what the cloud says changed */
static void sync_poll(void) {
    int64_t now = esp_timer_get_time();
    if (svc == SVC_DAV) dav_auth();
    char (*keys)[SS_KEY] = ext_alloc(NDIRTY * SS_KEY);
    if (!keys) return;
    xSemaphoreTake(lk, portMAX_DELAY);
    int nk = ndirty; memcpy(keys, dirty, (size_t)nk * SS_KEY); ndirty = 0;
    xSemaphoreGive(lk);
    if (nk && sync_some(keys, nk, "saves changed here")) {     /* not all went up: keep them for the next poll */
        xSemaphoreTake(lk, portMAX_DELAY);
        for (int i = 0; i < nk && ndirty < NDIRTY; i++) cs_cpy(dirty[ndirty++], SS_KEY, keys[i]);
        xSemaphoreGive(lk);
    }
    if (now - last_cloud_us >= CLOUD_POLL_US) {
        last_cloud_us = now;
        int n = be_changes(keys, NDIRTY);
        if (n >= 0 && err_net) { err_net = false; last_err[0] = 0; }
        if (n == -2) { if (svc == SVC_GOOGLE || now - last_full_us >= BLIND_EVERY_US) sync_all(); }
        else if (n > 0) sync_some(keys, n, "saves changed in the cloud");
        else if (n < 0) { err_net = true; snprintf(last_err, sizeof last_err, "the cloud did not answer (%d)", -n); }
    }
    free(keys);
}

static void mark_dirty(const char *key) {                    /* under lk */
    for (int i = 0; i < ndirty; i++) if (!strcmp(dirty[i], key)) return;
    if (ndirty < NDIRTY) cs_cpy(dirty[ndirty++], SS_KEY, key);
    else last_full_us = 0;                                    /* too many: compare all */
}

/* ---------- Google sign-in (as on a TV) ---------- */
static void g_signin_start(void) {
    char body[400];
    if (!g_id[0] || !g_sec[0]) { snprintf(last_err, sizeof last_err, "Google: the client ID and secret are missing"); return; }
    gd_body_device(g_id, body, sizeof body);
    hdr_t h[] = { { "Content-Type", "application/x-www-form-urlencoded" } };
    size_t got = 0;
    int c = http(HTTP_METHOD_POST, GD_DEVICE_URL, h, 1, body, strlen(body), NULL, 0, NULL, 0, lbuf, LBUF - 1, &got);
    if (c != 200 || !gd_parse_device((const char *)lbuf, got, &gdev)) {
        lbuf[got < LBUF ? got : LBUF - 1] = 0;
        char why[48] = ""; cs_json_str((const char *)lbuf, (const char *)lbuf + got, "error", why, sizeof why);
        snprintf(last_err, sizeof last_err, "Google did not give a code (%d %s)", c, why);
        return;
    }
    g_signing = true;
    g_dev_until = esp_timer_get_time() + (int64_t)gdev.expires * 1000000;
    g_next_poll = esp_timer_get_time() + (int64_t)gdev.interval * 1000000;
    last_err[0] = 0;
}
static void g_signin_poll(void) {
    int64_t now = esp_timer_get_time();
    if (now > g_dev_until) { g_signing = false; snprintf(last_err, sizeof last_err, "Google: the code ran out, start again"); return; }
    if (now < g_next_poll) return;
    g_next_poll = now + (int64_t)gdev.interval * 1000000;
    char body[1000];
    if (!gd_body_poll(g_id, g_sec, gdev.device_code, body, sizeof body)) { g_signing = false; return; }
    hdr_t h[] = { { "Content-Type", "application/x-www-form-urlencoded" } };
    size_t got = 0;
    http(HTTP_METHOD_POST, GD_TOKEN_URL, h, 1, body, strlen(body), NULL, 0, NULL, 0, lbuf, LBUF - 1, &got);
    gtok->refresh[0] = 0;
    int r = gd_parse_token((const char *)lbuf, got, gtok);
    if (r == GD_TOK_PENDING) return;
    if (r == GD_TOK_SLOW) { gdev.interval += 5; return; }
    g_signing = false;
    if (r != GD_TOK_OK || !gtok->refresh[0]) { snprintf(last_err, sizeof last_err, "Google: not signed in (%s)", gtok->error[0] ? gtok->error : "no refresh token"); return; }
    cs_cpy(g_ref, sizeof g_ref, gtok->refresh); save_str("g_ref", g_ref);
    g_tok_until = now + (int64_t)(gtok->expires - 60) * 1000000;
    snprintf(bearer, 2100, "Bearer %s", gtok->access);
    g_root[0] = 0; gdir_n = 0; g_ptok[0] = 0;
    say_line("Save backups: signed in to Google Drive");
    sync_now = true;
}

/* ---------- the virtual SD card's files (vcard.c) ----------
   One save per file: the key is "@" and the hash of its path (keys are short), the path is the save's meta. Every
   version shares its unchanged blocks with the one before, so SS_KEEP versions of a VMU image cost little. */
static void vkey(const char *path, char *key) {
    if (sc_key(path, key)) return;                           /* a Serial VMU image: a readable one, the cloud's folder too */
    char up[SS_META_MAX]; size_t n = 0;
    for (; path[n] && n < sizeof up; n++) up[n] = (char)(path[n] >= 'a' && path[n] <= 'z' ? path[n] - 32 : path[n]);
    snprintf(key, SS_KEY, "@%016llx", (unsigned long long)ss_hash((const uint8_t *)up, n));
}
bool vstore_open(char *why, size_t cap) {
    xSemaphoreTake(lk, portMAX_DELAY);
    bool ok = store_open();
    if (!ok) snprintf(why, cap, "%.90s", last_err);
    xSemaphoreGive(lk);
    return ok;
}
bool vstore_list(int want, char *path, size_t cap, uint32_t *size) {
    /* asked for 0, 1, 2, ... in a row by one task: it goes on where it stood (from the start each time took seconds
       with a hundred games) */
    static uint32_t at;
    bool ok = false;
    xSemaphoreTake(lk, portMAX_DELAY);
    if (!want) at = 0;
    for (; at < st->ns && !ok; at++) {
        uint32_t i = at;
        if (st->sv[i].key[0] != '@' || ss_newest(st, st->sv[i].key, NULL) != st->sv[i].ver) continue;
        const uint8_t *m; uint16_t ml; ss_save_t v = st->sv[i];
        if (!ss__save_hashes(st, &v, &m, &ml) || !ml || ml >= cap) continue;   /* damaged: the next one takes its place */
        memcpy(path, m, ml); path[ml] = 0; *size = v.size; ok = true;
    }
    xSemaphoreGive(lk);
    return ok;
}
/* May the card's files go to flash now? Not while the Dreamcast is online (a flash write stops the caches for a
   moment). The W5500 counts as in use for 30 s after its last frame, too long here: openMenu's backup right after an
   online game, or a console switched off then, would have to wait. 5 quiet seconds are enough: a game does not write
   the card. */
bool vstore_may_write(void) { return !dcnet_active() && !ppp_srv_up() && !dc_eth_recent(5000000) && !wired_dc_recent(5000000); }
int vstore_put(const char *path, const uint8_t *d, uint32_t n, void (*idle)(void)) {
    char key[SS_KEY]; size_t l = strlen(path);
    if (!l || l > SS_META_MAX || !n) return SS_ERR_ARG;
    if (!vstore_may_write()) return SS_ERR_IO;
    vkey(path, key);
    wr_begin(idle);
    uint32_t v; int r = ss_put(st, key, path, (uint16_t)l, d, n, now_unix(), &v);
    char cp[SC_PATH]; if (r == SS_OK && sc_path(key, cp)) mark_dirty(key);
    wr_end();
    return r;
}
int vstore_cloud(const char *path) {
    char key[SS_KEY];
    if (!sc_key(path, key)) return -1;
    xSemaphoreTake(lk, portMAX_DELAY);
    bool there = on && svc && base_get(key).have;
    for (int i = 0; i < ndirty; i++) if (!strcmp(dirty[i], key)) there = false;
    xSemaphoreGive(lk);
    return there;
}
int vstore_del(const char *path, void (*idle)(void)) {
    char key[SS_KEY]; vkey(path, key);
    if (!vstore_may_write()) return SS_ERR_IO;
    wr_begin(idle); int r = ss_delete(st, key); wr_end();
    return r;
}
int vstore_hashes(const char *path, uint64_t *hh, uint32_t *nblk) {
    char key[SS_KEY]; vkey(path, key);
    xSemaphoreTake(lk, portMAX_DELAY); int r = ss_hashes(st, key, hh, nblk); xSemaphoreGive(lk);
    return r;
}
bool vstore_block(uint64_t h, uint8_t *out) {
    xSemaphoreTake(lk, portMAX_DELAY); bool ok = ss_block(st, h, out); xSemaphoreGive(lk);
    return ok;
}

/* ---------- the task ---------- */
/* what the page shows as the state goes into the log too: an error when it comes or changes (at most one line in
   30 s), when it is over, and what was copied (2026-12-24: a failed copy left no trace in the session log) */
static void say_state(void) {
    static char said[sizeof last_err]; static int64_t t; static uint32_t up0, down0;
    if (n_up != up0 || n_down != down0) {
        say_line("Save backups: copied %lu to the cloud, %lu from it", (unsigned long)(n_up - up0), (unsigned long)(n_down - down0));
        up0 = n_up; down0 = n_down;
    }
    int64_t now = esp_timer_get_time();
    if (!strcmp(said, last_err) || (t && now - t < 30000000)) return;
    t = now;
    if (last_err[0]) say_line("Save backups: FAULT: %s", last_err);
    else say_line("Save backups: works again");
    strlcpy(said, last_err, sizeof said);
}
static void cs_task(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        say_state();
        if (!on) continue;
        if (!mounted) {
            xSemaphoreTake(lk, portMAX_DELAY);
            bool ok = busy() ? false : store_open();
            xSemaphoreGive(lk);
            if (!ok) { vTaskDelay(pdMS_TO_TICKS(10000)); continue; }
        }
        if (svc == SVC_GOOGLE && g_signing && wifi_sta_up()) g_signin_poll();
        int64_t now = esp_timer_get_time();
        if (!svc || !wifi_sta_up() || busy() || g_signing || vcard_in_use()) continue;
        if (sync_now || !last_full_us || now - last_full_us >= FULL_EVERY_US) { sync_now = false; sync_all(); }
        else if (now - last_sync_us >= LOCAL_POLL_US) sync_poll();
    }
}
static void start_task(void) {
    if (task) { xTaskNotifyGive(task); return; }
    if (xTaskCreate(cs_task, "cloudsave", 10240, NULL, 2, &task) != pdPASS) { task = NULL; snprintf(last_err, sizeof last_err, "no memory for the task"); }
}

/* ---------- the page's API ---------- */
static size_t jstr(char *o, size_t cap, const char *s) {
    size_t k = 0;
    if (cap < 3) return 0;
    o[k++] = '"';
    for (; *s && k + 8 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { o[k++] = '\\'; o[k++] = (char)c; }
        else if (c < 32) k += (size_t)snprintf(o + k, cap - k, "\\u%04x", c);
        else o[k++] = (char)c;
    }
    o[k++] = '"'; o[k] = 0;
    return k;
}

/* the page's web task only: counted every 10 s, not while the Dreamcast reads the virtual card (it waits for the same lock) */
bool vstore_usage(int *vmu, unsigned long *free_kb) {
    static int64_t t; static int nv; static uint32_t kb; static bool have;
    if (!mounted) return false;
    int64_t now = esp_timer_get_time();
    if ((!have || now - t > 10000000) && !vcard_in_use() && xSemaphoreTake(lk, 0) == pdTRUE) {
        t = now; nv = 0;
        for (uint32_t i = 0; i < st->ns; i++)
            if (st->sv[i].key[0] != '@' && !strchr(st->sv[i].key, '~') && ss_newest(st, st->sv[i].key, NULL) == st->sv[i].ver) nv++;
        uint32_t live = ss_live_bytes(st), cap = ss_capacity(st);
        kb = cap > live ? (cap - live) >> 10 : 0; have = true;
        xSemaphoreGive(lk);
    }
    *vmu = nv; *free_kb = kb;
    return have;
}

/* the home card: "flash" 0 not used, 1 it keeps files (the virtual SD card, VMU saves), 3 it does not work; "cloud" 0 off,
   1 on, 2 comparing or copying, 3 a problem ("err"); "way" 1 a save goes up now, 2 down (kept 3 s: the page asks once a
   second). The cloud gets what is in the flash, never what is on a card in the slot. */
size_t store_info_json(char *out, size_t cap) {
    bool ready = on && (svc == SVC_DAV ? d_url[0] != 0 : svc == SVC_GOOGLE && g_ref[0]), fail = on && task && !mounted && last_err[0];
    bool moved = way && esp_timer_get_time() - way_us < 3000000;
    size_t k = (size_t)snprintf(out, cap, "{\"use\":%s,\"vcard\":%s,\"flash\":%d,\"cloud\":%d,\"way\":%d,\"svc\":%d,\"cn\":%d,\"err\":", sdfs_using() ? "true" : "false",
                                vcard_up() ? "true" : "false", fail ? 3 : vcard_up() || on, fail ? 0 : ready && (fbuf || moved) ? 2 : on && svc && last_err[0] ? 3 : ready,
                                moved ? way : 0, svc, n_cloud);
    k += jstr(out + k, cap - k, on ? last_err : "");
    return k + (size_t)snprintf(out + k, cap - k, "}");
}

/* GET /api/saves */
static esp_err_t get_saves(httpd_req_t *r) {
    const size_t cap = 24576;
    char *o = malloc(cap);
    if (!o) { httpd_resp_send_500(r); return ESP_FAIL; }
    size_t k = 0;
    k += (size_t)snprintf(o + k, cap - k, "{\"on\":%s,\"svc\":%d,\"open\":%s,\"busy\":%s,\"err\":", on ? "true" : "false", svc, mounted ? "true" : "false", busy() ? "true" : "false");
    k += jstr(o + k, cap - k, last_err);
    k += (size_t)snprintf(o + k, cap - k, ",\"state\":"); k += jstr(o + k, cap - k, state_txt);
    k += (size_t)snprintf(o + k, cap - k, ",\"url\":"); k += jstr(o + k, cap - k, d_url);
    k += (size_t)snprintf(o + k, cap - k, ",\"user\":"); k += jstr(o + k, cap - k, d_user);
    k += (size_t)snprintf(o + k, cap - k, ",\"gid\":"); k += jstr(o + k, cap - k, g_id);
    k += (size_t)snprintf(o + k, cap - k, ",\"pass_set\":%s,\"gsec_set\":%s,\"gsigned\":%s,\"gcode\":", d_pass[0] ? "true" : "false", g_sec[0] ? "true" : "false", g_ref[0] ? "true" : "false");
    k += jstr(o + k, cap - k, g_signing ? gdev.user_code : "");
    k += (size_t)snprintf(o + k, cap - k, ",\"gurl\":"); k += jstr(o + k, cap - k, g_signing ? gdev.url : "");
    k += (size_t)snprintf(o + k, cap - k, ",\"ago\":%ld,\"up\":%lu,\"down\":%lu,\"conflicts\":%lu",
                          last_sync_us ? (long)((esp_timer_get_time() - last_sync_us) / 1000000) : -1L, (unsigned long)n_up, (unsigned long)n_down, (unsigned long)n_conflict);
    uint8_t *pb = mounted ? ext_alloc(FILE_MAX) : NULL;   /* not fbuf: the sync task uses it */
    if (pb) {
        xSemaphoreTake(lk, portMAX_DELAY);
        ss_stats_t x; ss_stats(st, &x);
        k += (size_t)snprintf(o + k, cap - k, ",\"stats\":{\"saves\":%lu,\"games\":%lu,\"blocks\":%lu,\"packed\":%lu,\"raw\":%lu,\"live\":%lu,\"cap\":%lu,\"erases\":%lu},\"list\":[",
                              (unsigned long)x.saves, (unsigned long)x.keys, (unsigned long)x.blocks, (unsigned long)x.packed, (unsigned long)x.raw,
                              (unsigned long)x.live, (unsigned long)x.cap, (unsigned long)x.erases);
        bool first = true;
        for (uint32_t i = 0; i < st->ns && k + 400 < cap; i++) {
            uint32_t ni = i;
            if (st->sv[i].key[0] == '@') continue;                                  /* the virtual SD card's: listed there */
            if (ss_newest(st, st->sv[i].key, &ni) != st->sv[i].ver) continue;      /* one row per key: its newest */
            int nv = 0; for (uint32_t j = 0; j < st->ns; j++) if (!strncmp(st->sv[j].key, st->sv[i].key, SS_KEY)) nv++;
            const uint8_t *m; uint16_t ml; char desc[40] = "";
            ss_save_t v = st->sv[i];
            if (!vcard_in_use() && ss__save_hashes(st, &v, &m, &ml) && ml >= VF_DIRENT) {
                vf_dirent_t e;
                if (vf_dirent_parse(m, &e) && ss_get(st, v.key, v.ver, pb, FILE_MAX, NULL, NULL, NULL, NULL, NULL) == SS_OK) vf_desc(pb, v.size, &e, desc, sizeof desc);
            }
            k += (size_t)snprintf(o + k, cap - k, "%s{\"key\":", first ? "" : ","); first = false;
            k += jstr(o + k, cap - k, v.key);
            k += (size_t)snprintf(o + k, cap - k, ",\"desc\":"); k += jstr(o + k, cap - k, desc);
            cs_side_t b = base_get(v.key);
            k += (size_t)snprintf(o + k, cap - k, ",\"ver\":%lu,\"n\":%d,\"time\":%lu,\"size\":%lu,\"synced\":%s}", (unsigned long)v.ver, nv,
                                  (unsigned long)v.time, (unsigned long)v.size, b.have ? "true" : "false");
        }
        xSemaphoreGive(lk);
        k += (size_t)snprintf(o + k, cap - k, "]");
        free(pb);
    }
    k += (size_t)snprintf(o + k, cap - k, "}");
    httpd_resp_set_type(r, "application/json");
    httpd_resp_send(r, o, (ssize_t)k);
    free(o);
    return ESP_OK;
}

/* GET /api/save?key=K&ver=V&fmt=dci|vms|vmi */
static esp_err_t get_save(httpd_req_t *r) {
    char q[128], key[SS_KEY] = "", v[12] = "0", fmt[8] = "dci";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) {
        httpd_query_key_value(q, "key", key, sizeof key);
        httpd_query_key_value(q, "ver", v, sizeof v);
        httpd_query_key_value(q, "fmt", fmt, sizeof fmt);
    }
    if (!mounted) { httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, "save backups are off"); return ESP_FAIL; }
    uint8_t *b = ext_alloc(FILE_MAX * 2);
    if (!b) { httpd_resp_send_500(r); return ESP_FAIL; }
    uint32_t size = 0, ver = 0, time = 0; uint8_t meta[SS_META_MAX]; uint16_t ml = 0;
    xSemaphoreTake(lk, portMAX_DELAY);
    int rr = ss_get(st, key, (uint32_t)strtoul(v, NULL, 10), b, FILE_MAX, &size, meta, &ml, &ver, &time);
    xSemaphoreGive(lk);
    if (rr != SS_OK) { free(b); httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, "no such save"); return ESP_FAIL; }
    vf_dirent_t e;
    if (ml < VF_DIRENT || !vf_dirent_parse(meta, &e)) { make_dirent(key, size, meta); vf_dirent_parse(meta, &e); }
    char res[9]; res_of(key, res);
    char cd[96]; const uint8_t *out = b; size_t n = size;
    if (!strcmp(fmt, "vms")) snprintf(cd, sizeof cd, "attachment; filename=\"%s.VMS\"", res);
    else if (!strcmp(fmt, "vmi")) {
        char desc[40]; vf_desc(b, size, &e, desc, sizeof desc);
        vf_vmi_build(&e, res, desc, "DC-PicoLink", size, b + FILE_MAX); out = b + FILE_MAX; n = VF_VMI;
        snprintf(cd, sizeof cd, "attachment; filename=\"%s.VMI\"", res);
    } else {
        n = vf_dci_build(&e, b, size, b + FILE_MAX); out = b + FILE_MAX;
        snprintf(cd, sizeof cd, "attachment; filename=\"%s_v%lu.DCI\"", key, (unsigned long)ver);
    }
    httpd_resp_set_type(r, "application/octet-stream");
    httpd_resp_set_hdr(r, "Content-Disposition", cd);
    httpd_resp_send(r, (const char *)out, (ssize_t)n);
    free(b);
    return ESP_OK;
}

/* 0.5.0.23 named every file of the virtual card by a hash: once, to the names of today */
static void rename_cards(void) {                             /* under lk */
    uint8_t *b = NULL;
    for (uint32_t i = 0; i < st->ns; i++) {
        ss_save_t s = st->sv[i]; const uint8_t *m; uint16_t ml; char path[SS_META_MAX + 1], key[SS_KEY];
        if (s.key[0] != '@' || strchr(s.key, '.') || !ss__save_hashes(st, &s, &m, &ml) || !ml || ml > SS_META_MAX) continue;
        memcpy(path, m, ml); path[ml] = 0;
        if (!sc_key(path, key) || (!b && !(b = ext_alloc(FILE_MAX)))) continue;
        uint32_t n, v;
        if (ss_get(st, s.key, 0, b, FILE_MAX, &n, NULL, NULL, NULL, NULL) != SS_OK || ss_put(st, key, path, ml, b, n, s.time, &v) != SS_OK) continue;
        if (ss_delete(st, s.key) != SS_OK) break;            /* else the same one for ever */
        i = (uint32_t)-1;                                    /* the list changed: from the start */
    }
    free(b);
}

static int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/* POST /api/saves?op=put&name=F (body: the file; .VMS with vmi=<hex of the .VMI>) | op=del&key=K |
   op=cfg (body: on, svc, url, user, pass, gid, gsec as a form) | op=sync | op=gsignin | op=gsignout */
static esp_err_t post_saves(httpd_req_t *r) {
    char q[400] = "", op[12] = "";
    httpd_req_get_url_query_str(r, q, sizeof q);
    httpd_query_key_value(q, "op", op, sizeof op);
    const char *msg = "ok";
    char mb[120];
    if (!strcmp(op, "put")) {
        char name[64] = "", vh[VF_VMI * 2 + 2] = "";
        httpd_query_key_value(q, "name", name, sizeof name);
        httpd_query_key_value(q, "vmi", vh, sizeof vh);
        if (!on || !mounted) msg = "switch save backups on first";
        else if (busy()) msg = "not while the Dreamcast is online (the flash write would stall the link)";
        else if (r->content_len <= 0 || r->content_len > (int)FILE_MAX) msg = "the file is empty or too big";
        else {
            uint8_t *b = ext_alloc(FILE_MAX);
            size_t got = 0;
            while (b && got < (size_t)r->content_len) { int k = httpd_req_recv(r, (char *)b + got, (size_t)r->content_len - got); if (k <= 0) break; got += (size_t)k; }
            if (!b || got != (size_t)r->content_len) msg = "the upload broke off";
            else {
                vf_dirent_t e; uint8_t de[VF_DIRENT]; uint8_t *data = b; size_t n = got; bool ok = true;
                size_t nl = strlen(name);
                bool dci = nl > 4 && !strcasecmp(name + nl - 4, ".dci");
                if (dci) { ok = vf_dci_parse(b, got, &e, &data, &n); if (ok) vf_dirent_build(&e, de); }
                else {
                    uint8_t vmi[VF_VMI]; uint32_t vs = 0; size_t hl = strlen(vh);
                    bool have = hl == VF_VMI * 2;
                    for (size_t i = 0; have && i < VF_VMI; i++) { int a = hexval(vh[2 * i]), c = hexval(vh[2 * i + 1]); if (a < 0 || c < 0) have = false; else vmi[i] = (uint8_t)(a << 4 | c); }
                    if (have && vf_vmi_parse(vmi, VF_VMI, &e, &vs)) { vf_dirent_build(&e, de); if (vs && vs < n) n = vs; }
                    else { char base[13]; size_t bn = nl > 4 ? nl - 4 : nl; if (bn > 12) bn = 12; memcpy(base, name, bn); base[bn] = 0; make_dirent(base, (uint32_t)n, de); vf_dirent_parse(de, &e); }
                }
                if (!ok) msg = "not a .DCI file";
                else {
                    char key[SS_KEY]; vf_key(&e, key, sizeof key);
                    uint32_t ver = 0;
                    wr_begin(NULL);
                    int rr = ss_put(st, key, de, VF_DIRENT, data, (uint32_t)n, now_unix(), &ver);
                    if (rr == SS_OK) mark_dirty(key);
                    wr_end();
                    if (rr == SS_OK) { snprintf(mb, sizeof mb, "kept as %s, version %lu", key, (unsigned long)ver); msg = mb; start_task(); }
                    else { snprintf(mb, sizeof mb, "not kept (store error %d)", rr); msg = mb; }
                }
            }
            free(b);
        }
    } else if (!strcmp(op, "del")) {
        char key[SS_KEY] = "";
        httpd_query_key_value(q, "key", key, sizeof key);
        if (!mounted) msg = "save backups are off";
        else if (busy()) msg = "not while the Dreamcast is online";
        else { wr_begin(NULL); int rr = ss_delete(st, key); wr_end(); msg = rr == SS_OK ? "deleted here (the cloud keeps its copy)" : "no such save"; }
    } else if (!strcmp(op, "cfg")) {
        char b[700] = "", v[300];
        int n = httpd_req_recv(r, b, sizeof b - 1);
        if (n > 0) b[n] = 0;
        if (httpd_query_key_value(b, "on", v, sizeof v) == ESP_OK) { on = v[0] == '1'; save_u8("on", on); if (on) start_task(); }
        if (httpd_query_key_value(b, "svc", v, sizeof v) == ESP_OK) { int s = atoi(v); if (s != svc) { svc = s; n_cloud = -1; save_u8("svc", (uint8_t)s); last_err[0] = 0; sync_now = true; snap_have = false; nsnap = 0; g_ptok[0] = 0; } }
        if (httpd_query_key_value(b, "url", v, sizeof v) == ESP_OK) { char d[160]; cs_urldec(v, strlen(v), d, sizeof d); cs_cpy(d_url, sizeof d_url, d); save_str("dav_url", d_url); }
        if (httpd_query_key_value(b, "user", v, sizeof v) == ESP_OK) { char d[64]; cs_urldec(v, strlen(v), d, sizeof d); cs_cpy(d_user, sizeof d_user, d); save_str("dav_user", d_user); }
        if (httpd_query_key_value(b, "pass", v, sizeof v) == ESP_OK && v[0]) { char d[64]; cs_urldec(v, strlen(v), d, sizeof d); cs_cpy(d_pass, sizeof d_pass, d); save_str("dav_pass", d_pass); }
        if (httpd_query_key_value(b, "gid", v, sizeof v) == ESP_OK) { char d[128]; cs_urldec(v, strlen(v), d, sizeof d); cs_cpy(g_id, sizeof g_id, d); save_str("g_id", g_id); }
        if (httpd_query_key_value(b, "gsec", v, sizeof v) == ESP_OK && v[0]) { char d[64]; cs_urldec(v, strlen(v), d, sizeof d); cs_cpy(g_sec, sizeof g_sec, d); save_str("g_sec", g_sec); }
        if (on) { sync_now = true; start_task(); }
    } else if (!strcmp(op, "sync")) { sync_now = true; if (on) start_task(); else msg = "switch save backups on first"; }
    else if (!strcmp(op, "gsignin")) { if (!on) msg = "switch save backups on first"; else { g_signin_start(); msg = g_signing ? "open the address and type in the code" : last_err; start_task(); } }
    else if (!strcmp(op, "gsignout")) { g_ref[0] = 0; save_str("g_ref", ""); gtok->access[0] = 0; g_tok_until = 0; g_root[0] = 0; gdir_n = 0; g_signing = false; }
    else msg = "unknown";
    httpd_resp_sendstr(r, msg);
    return ESP_OK;
}

void cloudsave_register(void *h) {
    static const httpd_uri_t u[] = {
        { .uri = "/api/saves", .method = HTTP_GET, .handler = get_saves },
        { .uri = "/api/saves", .method = HTTP_POST, .handler = post_saves },
        { .uri = "/api/save", .method = HTTP_GET, .handler = get_save },
    };
    for (size_t i = 0; i < sizeof u / sizeof u[0]; i++) web_reg((httpd_handle_t)h, &u[i]);
}

void cloudsave_start(void) {
    lk = xSemaphoreCreateMutex(); wlk = xSemaphoreCreateMutex();
    bases = ext_alloc(NBASE * sizeof(base_t));
    lbuf = ext_alloc(LBUF);
    bearer = ext_alloc(2100);
    gdir = ext_alloc(GDIRS * sizeof *gdir);
    dirty = ext_alloc(NDIRTY * SS_KEY);
    snap = ext_alloc(NSNAP * sizeof *snap);
    if (!gtok) gtok = ext_alloc(sizeof *gtok);
    uint8_t mac[6] = { 0 };
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(box_id, sizeof box_id, "dcpl-%02x%02x%02x", mac[3], mac[4], mac[5]);
    load_settings();
    if (on) start_task();
}
