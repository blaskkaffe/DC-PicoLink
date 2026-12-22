/*
 * The SD card in the cable's slot as files for the web page: saves to and from a computer
 * over Wi-Fi. The cable moves 512-byte blocks (sdlink_model.h, LINK_CH_SD); FatFs runs here.
 *
 * Shared, the Dreamcast first: the card stays the Dreamcast's. The page reads (lists, downloads)
 * between the Dreamcast's own requests, without taking anything. To write (upload, delete, new
 * folder) the page takes the card: the cable allows it once the Dreamcast has left the card
 * alone for 3 s (the page waits up to WAIT_OWN_MS for that), and while the page writes the
 * Dreamcast's requests wait. The card goes back as soon as the file is done when the Dreamcast
 * is waiting, else after GIVE_IDLE_US without a write. After the Dreamcast wrote, the FAT is
 * read again before the next operation. A cable without shared reads: as before (take, then
 * the Dreamcast sees no card until it is given back).
 * Only the web server's task calls in here (one request at a time); answers from the cable
 * arrive in the link task (sdfs_from_cable).
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_http_server.h"
#include "ff.h"
#include "diskio_impl.h"
#include "link_model.h"
#include "sdlink_model.h"
#include "playing_model.h"
#include "app.h"

#define ANSWER_MS     1500                /* per block, or per state question */
#define SHARED_READ_MS 5000               /* a block read between the Dreamcast's requests may wait longer */
#define IDLE_GIVE_US  (10LL * 60 * 1000000)  /* older cables: the page's whole loan */
#define GIVE_IDLE_US  (2LL * 1000000)        /* shared: writing done, the card goes back */
#define WAIT_OWN_MS   20000                  /* shared: how long a write waits for the Dreamcast to finish */

static sdlk_esp_t e;
static portMUX_TYPE mx = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t wake;
static uint16_t tag;
static uint8_t ask;
static BYTE pdrv = 0xFF;
static FATFS *fs;                         /* mounted while not NULL */
static char drv[4];                       /* "N:" */
#define XFER_BUF 4096
typedef struct { FIL f; uint8_t b[XFER_BUF]; } xfer_t;   /* one file transfer from or to the page */
static int64_t last_op_us;
static bool lost;                         /* the cable took the card back while we had it */
static bool owning;                       /* we hold the card for writing (SDLK_TAKEN) */
static uint16_t mount_dcw;                /* the Dreamcast's write count when the FAT was read */
static int64_t last_write_us;
static bool shared(void) { return (e.state & SDLK_SHARE) != 0; }
/* reading or writing in the last 3 s, or holding it so that the Dreamcast waits */
bool sdfs_using(void) {
    int64_t t = esp_timer_get_time();
    return owning || (fs && !lost && !shared()) || (last_op_us && t - last_op_us < 3000000) || (last_write_us && t - last_write_us < 3000000);
}

/* link task: one packet from the cable */
void sdfs_from_cable(const uint8_t *p, size_t n) {
    portENTER_CRITICAL(&mx);
    bool moved = sdlk_esp_rx(&e, p, n);
    if (p[0] == 'S' && n > 1 && !(p[1] & SDLK_TAKEN) && (owning || (fs && !(p[1] & SDLK_SHARE)))) lost = true;
    portEXIT_CRITICAL(&mx);
    if (moved && wake) xSemaphoreGive(wake);
}

/* wait until done() or ms without progress */
static bool wait_for(bool (*done)(void), int ms) {
    for (;;) {
        portENTER_CRITICAL(&mx); bool d = done(); portEXIT_CRITICAL(&mx);
        if (d) return true;
        if (xSemaphoreTake(wake, pdMS_TO_TICKS(ms) + 1) != pdTRUE) {
            portENTER_CRITICAL(&mx); d = done(); portEXIT_CRITICAL(&mx);
            return d;
        }
    }
}
static bool got_state(void) { return e.state_seq && e.ask == ask; }
static bool got_all(void) { return e.failed || e.got == e.n; }
static bool got_ack(void) { return e.failed || e.written; }

/* ask the cable for its state (also keeps the loan alive) */
static bool ask_state(uint8_t op, uint8_t on) {
    uint8_t m[3];
    size_t k;
    portENTER_CRITICAL(&mx); ask++; portEXIT_CRITICAL(&mx);
    if (op == 'T') { m[0] = 'T'; m[1] = on; m[2] = ask; k = 3; } else { m[0] = '?'; m[1] = ask; k = 2; }
    xSemaphoreTake(wake, 0);
    if (!link_send(LINK_CH_SD, m, k)) return false;
    return wait_for(got_state, ANSWER_MS);
}

/* ---- FatFs disk over the link ---- */
static DSTATUS d_status(BYTE pd) { (void)pd; return (e.state & SDLK_CARD) && (e.state & (SDLK_TAKEN | SDLK_SHARE)) ? 0 : STA_NOINIT; }
static DSTATUS d_init(BYTE pd) { return d_status(pd); }
static DRESULT d_read(BYTE pd, BYTE *buf, DWORD lba, UINT count) {
    (void)pd;
    while (count) {
        UINT k = count > SDLK_MAX_RUN ? SDLK_MAX_RUN : count;
        uint8_t m[8] = { 'R', 0, 0, 0, 0, 0, 0, (uint8_t)k };
        portENTER_CRITICAL(&mx);
        e.tag = ++tag; e.lba0 = lba; e.n = (uint8_t)k; e.got = 0; e.dst = buf; e.failed = false;
        m[1] = (uint8_t)tag; m[2] = (uint8_t)(tag >> 8);
        portEXIT_CRITICAL(&mx);
        sdlk_put32(m + 3, lba);
        xSemaphoreTake(wake, 0);
        bool sent = false;
        for (int i = 0; i < 50 && !(sent = link_send(LINK_CH_SD, m, 8)); i++) link_wait_room(20);
        bool ok = sent && wait_for(got_all, owning ? ANSWER_MS : SHARED_READ_MS);   /* shared: the Dreamcast's blocks go first */
        portENTER_CRITICAL(&mx);
        ok = ok && !e.failed && e.got == k;
        e.dst = NULL; e.tag = 0;                       /* late answers go nowhere */
        portEXIT_CRITICAL(&mx);
        if (!ok) return RES_ERROR;
        buf += 512u * k; lba += k; count -= k;
    }
    return RES_OK;
}
static DRESULT d_write(BYTE pd, const BYTE *buf, DWORD lba, UINT count) {
    (void)pd;
    static uint8_t m[7 + 512];
    for (UINT i = 0; i < count; i++) {
        m[0] = 'W';
        portENTER_CRITICAL(&mx);
        e.tag = ++tag; e.failed = false; e.written = false;
        m[1] = (uint8_t)tag; m[2] = (uint8_t)(tag >> 8);
        portEXIT_CRITICAL(&mx);
        sdlk_put32(m + 3, lba + i);
        memcpy(m + 7, buf + 512u * i, 512);
        xSemaphoreTake(wake, 0);
        bool sent = false;
        for (int k = 0; k < 50 && !(sent = link_send(LINK_CH_SD, m, sizeof m)); k++) link_wait_room(20);
        bool ok = sent && wait_for(got_ack, ANSWER_MS);
        portENTER_CRITICAL(&mx);
        ok = ok && e.written;
        e.tag = 0;
        portEXIT_CRITICAL(&mx);
        if (!ok) return RES_ERROR;
    }
    return RES_OK;
}
static DRESULT d_ioctl(BYTE pd, BYTE cmd, void *b) {
    (void)pd;
    switch (cmd) {
    case CTRL_SYNC: return RES_OK;                     /* every write is on the card when it returns */
    case GET_SECTOR_COUNT: *(LBA_t *)b = e.blocks; return RES_OK;
    case GET_SECTOR_SIZE: *(WORD *)b = 512; return RES_OK;
    case GET_BLOCK_SIZE: *(DWORD *)b = 1; return RES_OK;
    default: return RES_PARERR;
    }
}
static const ff_diskio_impl_t disk = { .init = d_init, .status = d_status, .read = d_read, .write = d_write, .ioctl = d_ioctl };

static void unmount(void) {
    if (!fs) return;
    f_mount(NULL, drv, 0);
    free(fs); fs = NULL;
}

static const char *mount(void) {
    if (pdrv == 0xFF) {
        if (ff_diskio_get_drive(&pdrv) != ESP_OK) return "no free FatFs drive";
        ff_diskio_register(pdrv, &disk);
        drv[0] = (char)('0' + pdrv % 10); drv[1] = ':'; drv[2] = 0;   /* FatFs drives 0..9 */
    }
    fs = calloc(1, sizeof *fs);
    if (!fs) return "out of memory";
    mount_dcw = e.dcw;
    FRESULT r = f_mount(fs, drv, 1);
    if (r != FR_OK) {
        free(fs); fs = NULL;
        return r == FR_NO_FILESYSTEM ? "no FAT32 file system on the card" : "the card could not be read";
    }
    return NULL;
}

/* shared: the card mounted for reading, with a FAT read after the Dreamcast's last write */
static const char *refresh(void) {
    if (!ask_state('?', 0)) return "the cable did not answer (is it up to date?)";
    if (!(e.state & SDLK_CARD)) { unmount(); return e.state & SDLK_PI ? "the Pi's dcsd serves the SD card" : "no card in the slot"; }
    if (fs && e.dcw != mount_dcw) unmount();              /* the Dreamcast wrote: its FAT is newer */
    return fs ? NULL : mount();
}

static void give_back(const char *why) {
    if (!owning) return;
    owning = false;
    ask_state('T', 0);
    mount_dcw = e.dcw;                                     /* our own writes are in our FAT already */
    say_line("SD card: the web page is done writing (%s); the Dreamcast has the card", why);
}

/* shared: hold the card for writing; waits while the Dreamcast uses it */
static const char *own(void) {
    if (owning && !lost && (e.state & SDLK_TAKEN)) return NULL;
    owning = false; lost = false;
    int64_t t0 = esp_timer_get_time();
    bool told = false;
    for (;;) {
        if (!ask_state('T', 1)) return "the cable did not answer";
        if (e.state & SDLK_TAKEN) break;
        if (!(e.state & SDLK_DC_BUSY)) return e.why[0] ? e.why : "the cable said no";
        if (esp_timer_get_time() - t0 > WAIT_OWN_MS * 1000LL) return "the Dreamcast keeps using the card; try again when it is done";
        if (!told) { say_line("SD card: the Dreamcast is using the card; the page waits to write"); told = true; }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    owning = true;
    if (fs && e.dcw != mount_dcw) unmount();              /* the Dreamcast wrote before we took it */
    if (!fs) { const char *w = mount(); if (w) { give_back("the card could not be read"); return w; } }
    return NULL;
}

/* after a write: straight back when the Dreamcast waits, else GIVE_IDLE_US later (sdfs_get "state") */
static void wrote(void) {
    last_write_us = esp_timer_get_time();
    if (owning && (e.state & SDLK_DC_WANTS)) give_back("the Dreamcast was waiting");
}

/* older cables: take the card (and mount it) or give it back; NULL = done, else why not */
static const char *take(bool on) {
    if (!on) {
        unmount();
        ask_state('T', 0);
        owning = false;
        say_line("SD card: given back to the Dreamcast");
        return NULL;
    }
    if (fs && !lost) return NULL;
    unmount(); lost = false;
    if (!ask_state('T', 1)) return "the cable did not answer (is it up to date?)";
    if (!(e.state & SDLK_TAKEN)) return e.why[0] ? e.why : "the cable said no";
    const char *w = mount();
    if (w) { ask_state('T', 0); return w; }
    say_line("SD card: the web page has the card (%lu MB); the Dreamcast sees none until it is given back", (unsigned long)(e.blocks / 2048u));
    return NULL;
}

/* ---- web API: /api/sd?op=... ---- */
static void url_dec(char *s) {
    char *o = s;
    for (; *s; s++) {
        if (*s == '%' && s[1] && s[2]) { char h[3] = { s[1], s[2], 0 }; *o++ = (char)strtol(h, NULL, 16); s += 2; }
        else *o++ = *s == '+' ? ' ' : *s;
    }
    *o = 0;
}
static bool arg(httpd_req_t *r, const char *key, char *out, size_t cap) {
    char q[400];
    if (httpd_req_get_url_query_str(r, q, sizeof q) != ESP_OK || httpd_query_key_value(q, key, out, cap) != ESP_OK) { out[0] = 0; return false; }
    url_dec(out);
    return true;
}
/* "0:" + the page's path (always starting with /) */
static bool full_path(httpd_req_t *r, char *out, size_t cap) {
    char p[280];
    if (!arg(r, "p", p, sizeof p) || p[0] != '/') return false;
    size_t a = strlen(drv), b = strlen(p);
    if (a + b + 1 > cap) return false;
    memcpy(out, drv, a); memcpy(out + a, p, b + 1);
    return true;
}
static void json_str(httpd_req_t *r, const char *s) {
    char b[600]; size_t o = 0;
    b[o++] = '"';
    for (; *s && o < sizeof b - 8; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { b[o++] = '\\'; b[o++] = (char)c; }
        else if (c < 32) o += (size_t)snprintf(b + o, sizeof b - o, "\\u%04x", c);
        else b[o++] = (char)c;
    }
    b[o++] = '"';
    httpd_resp_send_chunk(r, b, (ssize_t)o);
}
static esp_err_t reply(httpd_req_t *r, const char *err) {
    httpd_resp_set_type(r, "application/json");
    char b[160];
    if (err) { snprintf(b, sizeof b, "{\"ok\":false,\"err\":\"%s\"}", err); }
    else snprintf(b, sizeof b, "{\"ok\":true}");
    return httpd_resp_sendstr(r, b);
}
static const char *fr_text(FRESULT f) {
    switch (f) {
    case FR_NO_FILE: case FR_NO_PATH: return "not found";
    case FR_EXIST: return "already there";
    case FR_DENIED: return "not allowed (a folder that is not empty, or the card is full)";
    case FR_INVALID_NAME: return "a name FAT cannot keep";
    case FR_DISK_ERR: case FR_NOT_READY: return "the card did not answer";
    default: return "failed";
    }
}
/* the card is mounted and still ours; else why not */
/* before a file operation: reading (write false) or writing */
static const char *ready(bool write) {
    if (!ask_state('?', 0)) return "the cable did not answer (is it up to date?)";
    if (shared()) {
        if (lost) { lost = false; owning = false; }       /* the cable took it back: we ask again */
        if (write) return own();
        return owning ? (fs ? NULL : mount()) : refresh();
    }
    if (lost) { unmount(); lost = false; return "the cable gave the card back to the Dreamcast (take it again)"; }
    return fs ? NULL : "take the card first";
}

static esp_err_t sdfs_get_u(httpd_req_t *r) {
    char op[12];
    arg(r, "op", op, sizeof op);
    if (!wake) wake = xSemaphoreCreateBinary();
    if (!strcmp(op, "ls") || !strcmp(op, "get")) last_op_us = esp_timer_get_time();
    if (!strcmp(op, "state") || !op[0]) {
        bool ok = ask_state('?', 0);
        if (shared()) {
            if (lost) { lost = false; owning = false; }
            if (owning && (esp_timer_get_time() - last_write_us > GIVE_IDLE_US || (e.state & SDLK_DC_WANTS))) give_back("no more writes");
        } else {
            if (fs && !lost && esp_timer_get_time() - last_op_us > IDLE_GIVE_US) { take(false); say_line("SD card: 10 min without a file operation; back to the Dreamcast"); }
            if (lost) { unmount(); lost = false; }
        }
        char b[300];
        bool sh = shared();
        snprintf(b, sizeof b, "{\"cable\":%s,\"card\":%s,\"taken\":%s,\"mounted\":%s,\"dc_busy\":%s,\"pi\":%s,\"mb\":%lu,"
                 "\"shared\":%s,\"writing\":%s,\"dc_waits\":%s,\"why\":",
                 ok ? "true" : "false", (e.state & SDLK_CARD) ? "true" : "false", (e.state & SDLK_TAKEN) ? "true" : "false",
                 (fs || sh) ? "true" : "false", (e.state & SDLK_DC_BUSY) ? "true" : "false", (e.state & SDLK_PI) ? "true" : "false",
                 (unsigned long)(e.blocks / 2048u), sh ? "true" : "false", owning ? "true" : "false", (e.state & SDLK_DC_WANTS) ? "true" : "false");
        httpd_resp_set_type(r, "application/json");
        httpd_resp_send_chunk(r, b, HTTPD_RESP_USE_STRLEN);
        json_str(r, e.why);
        httpd_resp_send_chunk(r, "}", 1);
        return httpd_resp_send_chunk(r, NULL, 0);
    }
    const char *why = ready(false);
    char path[310];
    if (!why && !full_path(r, path, sizeof path)) why = "bad path";
    if (why) return reply(r, why);
    if (!strcmp(op, "ls")) {
        FF_DIR *d = malloc(sizeof *d);
        FILINFO *fi = malloc(sizeof *fi);
        FRESULT fr = d && fi ? f_opendir(d, path) : FR_NOT_ENOUGH_CORE;
        if (fr != FR_OK) { free(d); free(fi); return reply(r, fr_text(fr)); }
        httpd_resp_set_type(r, "application/json");
        httpd_resp_send_chunk(r, "{\"ok\":true,\"e\":[", HTTPD_RESP_USE_STRLEN);
        bool first = true;
        while (f_readdir(d, fi) == FR_OK && fi->fname[0]) {
            if (fi->fattrib & (AM_HID | AM_SYS)) continue;
            char b[64];
            httpd_resp_send_chunk(r, first ? "{\"n\":" : ",{\"n\":", HTTPD_RESP_USE_STRLEN);
            first = false;
            json_str(r, fi->fname);
            snprintf(b, sizeof b, ",\"d\":%d,\"s\":%lu}", (fi->fattrib & AM_DIR) ? 1 : 0, (unsigned long)fi->fsize);
            httpd_resp_send_chunk(r, b, HTTPD_RESP_USE_STRLEN);
        }
        f_closedir(d); free(d); free(fi);
        httpd_resp_send_chunk(r, "]}", 2);
        return httpd_resp_send_chunk(r, NULL, 0);
    }
    if (!strcmp(op, "get")) {
        xfer_t *x = malloc(sizeof *x);                /* the file and its buffer exist only for the transfer */
        FIL *f = x ? &x->f : NULL;
        FRESULT fr = f ? f_open(f, path, FA_READ) : FR_NOT_ENOUGH_CORE;
        if (fr != FR_OK) { free(x); return reply(r, fr_text(fr)); }
        const char *name = strrchr(path, '/'); name = name ? name + 1 : path;
        char cd[340];
        snprintf(cd, sizeof cd, "attachment; filename=\"%.300s\"", name);
        httpd_resp_set_type(r, "application/octet-stream");
        httpd_resp_set_hdr(r, "Content-Disposition", cd);
        uint8_t *b = x->b;
        UINT n = 0;
        esp_err_t er = ESP_OK;
        while (er == ESP_OK && f_read(f, b, XFER_BUF, &n) == FR_OK && n) er = httpd_resp_send_chunk(r, (const char *)b, (ssize_t)n);
        f_close(f); free(x);
        return httpd_resp_send_chunk(r, NULL, 0);
    }
    return reply(r, "unknown op");
}

static esp_err_t sdfs_post_u(httpd_req_t *r) {
    char op[12], v[4];
    arg(r, "op", op, sizeof op);
    if (!wake) wake = xSemaphoreCreateBinary();
    last_op_us = esp_timer_get_time();
    if (!strcmp(op, "take")) {
        arg(r, "on", v, sizeof v);
        if (shared()) {                                    /* nothing to take: the page reads any time, takes only to write */
            if (v[0] != '1') give_back("given back from the page");
            return reply(r, NULL);
        }
        return reply(r, take(v[0] == '1'));
    }
    const char *why = ready(true);
    char path[310];
    if (!why && !full_path(r, path, sizeof path)) why = "bad path";
    if (why) return reply(r, why);
    if (!strcmp(op, "rm")) { FRESULT fr = f_unlink(path); wrote(); return reply(r, fr == FR_OK ? NULL : fr_text(fr)); }
    if (!strcmp(op, "mkdir")) { FRESULT fr = f_mkdir(path); wrote(); return reply(r, fr == FR_OK ? NULL : fr_text(fr)); }
    if (!strcmp(op, "put")) {
        xfer_t *x = malloc(sizeof *x);
        FIL *f = x ? &x->f : NULL;
        FRESULT fr = f ? f_open(f, path, FA_WRITE | FA_CREATE_ALWAYS) : FR_NOT_ENOUGH_CORE;
        if (fr != FR_OK) { free(x); return reply(r, fr_text(fr)); }
        uint8_t *b = x->b;
        size_t left = r->content_len;
        UINT w = 0; int waits = 0;
        while (left && fr == FR_OK) {
            int k = httpd_req_recv(r, (char *)b, left < XFER_BUF ? left : XFER_BUF);
            /* a phone that stops sending must not keep the card (the Dreamcast's writes wait) nor the
               web server's one task: 4 timeouts (~20 s) end the upload */
            if (k == HTTPD_SOCK_ERR_TIMEOUT) { if (++waits >= 4) { fr = FR_INT_ERR; break; } continue; }
            waits = 0;
            if (k <= 0) { fr = FR_INT_ERR; break; }
            fr = f_write(f, b, (UINT)k, &w);
            if (fr == FR_OK && w != (UINT)k) fr = FR_DENIED;      /* full */
            left -= (size_t)k;
            if (fr == FR_OK && left && shared() && (e.state & SDLK_DC_WANTS)) {
                /* the Dreamcast asked for the card: what is written so far goes on the card with its
                   FAT (a consistent, shorter file), the card goes back within a few ms (KOS waits
                   about 100 ms for a block), and the upload goes on when the Dreamcast is done;
                   if the Dreamcast wrote meanwhile our FAT is old: stop, upload again */
                fr = f_sync(f);
                uint16_t before = e.dcw;
                FATFS *fs_before = fs;                                  /* the open file belongs to this mount */
                if (fr == FR_OK) give_back("the Dreamcast asked; the upload goes on after it");
                const char *w2 = fr == FR_OK ? own() : "write failed";
                bool same = fs && fs == fs_before && e.dcw == before;
                if (w2 || !same) {
                    if (fs && fs == fs_before) f_close(f);              /* synced: closing writes nothing */
                    free(x);
                    return reply(r, w2 ? w2 : "the Dreamcast wrote to the card meanwhile; the file is cut short: upload it again");
                }
            }
        }
        FRESULT fc = f_close(f); free(x);
        if (fr == FR_OK) fr = fc;
        if (fr != FR_OK) { f_unlink(path); wrote(); return reply(r, fr == FR_INT_ERR ? "the upload broke off" : fr_text(fr)); }
        wrote();
        say_line("SD card: %s written from the web page (%u bytes)", path + strlen(drv), (unsigned)r->content_len);
        return reply(r, NULL);
    }
    return reply(r, "unknown op");
}

/* one at a time: the web server's requests and the traffic log's saves (tracelog.c) */
static SemaphoreHandle_t op_lk;
static void op_lock(void) {
    static portMUX_TYPE m = portMUX_INITIALIZER_UNLOCKED;
    taskENTER_CRITICAL(&m);
    if (!op_lk) op_lk = xSemaphoreCreateMutex();
    taskEXIT_CRITICAL(&m);
    xSemaphoreTake(op_lk, portMAX_DELAY);
}
esp_err_t sdfs_get(httpd_req_t *r) { op_lock(); esp_err_t x = sdfs_get_u(r); xSemaphoreGive(op_lk); return x; }
esp_err_t sdfs_post(httpd_req_t *r) { op_lock(); esp_err_t x = sdfs_post_u(r); xSemaphoreGive(op_lk); return x; }

/* a file written from the box itself (the traffic log): folder/name made or appended to, its bytes
   from fill() until it gives 0. The card is taken as for an upload (waits while the Dreamcast uses
   it) and given back right after. Stops early, with what is written on the card, when the
   Dreamcast asks for the card: fill() is then not called again, so its bytes are not lost.
   NULL = done (*more: stopped early), else why not. */
const char *sdfs_save(const char *folder, const char *name, bool append,
                      size_t (*fill)(uint8_t *b, size_t cap, void *ctx), void *ctx, uint32_t *wrote_n, bool *more) {
    *wrote_n = 0; *more = false;
    op_lock();
    if (!wake) wake = xSemaphoreCreateBinary();
    last_op_us = esp_timer_get_time();
    const char *why = ready(true);
    char path[96];
    xfer_t *x = why ? NULL : malloc(sizeof *x);
    if (!why && !x) why = "out of memory";
    if (!why) {
        snprintf(path, sizeof path, "%s/%s", drv, folder);
        FRESULT fr = f_mkdir(path);
        if (fr != FR_OK && fr != FR_EXIST) why = fr_text(fr);
        snprintf(path, sizeof path, "%s/%s/%s", drv, folder, name);
        if (!why) {
            fr = f_open(&x->f, path, FA_WRITE | (append ? FA_OPEN_APPEND : FA_CREATE_ALWAYS));
            if (fr != FR_OK) why = fr_text(fr);
        }
        if (!why) {
            size_t k;
            while ((k = fill(x->b, XFER_BUF, ctx)) > 0) {
                UINT w = 0;
                fr = f_write(&x->f, x->b, (UINT)k, &w);
                if (fr == FR_OK && w != k) fr = FR_DENIED;
                if (fr != FR_OK) { why = fr == FR_DENIED ? "the card is full" : fr_text(fr); break; }
                *wrote_n += (uint32_t)k;
                if (shared() && (e.state & SDLK_DC_WANTS)) { *more = true; break; }   /* the Dreamcast first */
            }
            fr = f_close(&x->f);
            if (!why && fr != FR_OK) why = fr_text(fr);
        }
    }
    free(x);
    if (shared()) give_back("the traffic log is saved");
    else wrote();
    xSemaphoreGive(op_lk);
    return why;
}

/* ---- what is on the card in the slot, for the page: Serial VMU images, free space, the game that runs. Read
   between the Dreamcast's requests (shared cables only), when it left the card alone; counted again only after a
   write, and not while it is online. No flash here: the stack is in PSRAM. */
static struct { bool ok, counted; int saves; int32_t free_mb; } si = { .free_mb = -1 };
static play_t play; static char play_name[48];
static size_t small_file(FIL *f, const char *path, char *b, size_t cap) {
    char p[80]; UINT n = 0;
    snprintf(p, sizeof p, "%s/%s", drv, path);
    if (f_open(f, p, FA_READ) != FR_OK) return 0;
    if (f_read(f, b, (UINT)cap, &n) != FR_OK) n = 0;
    f_close(f);
    return n;
}
static void count_saves(FF_DIR *d, FF_DIR *d2, FILINFO *fi) {
    char p[80]; int k = 0;
    snprintf(p, sizeof p, "%s/OPENMENU/SAVES", drv);
    if (f_opendir(d, p) == FR_OK) {
        while (f_readdir(d, fi) == FR_OK && fi->fname[0]) {
            if (!(fi->fattrib & AM_DIR) || strlen(fi->fname) > 24) continue;
            snprintf(p, sizeof p, "%s/OPENMENU/SAVES/%.24s", drv, fi->fname);
            if (f_opendir(d2, p) != FR_OK) continue;
            while (f_readdir(d2, fi) == FR_OK && fi->fname[0]) if (!(fi->fattrib & AM_DIR) && play_is_slot(fi->fname)) k++;
            f_closedir(d2);
        }
        f_closedir(d);
    }
    si.saves = k;
    /* the free count the card itself keeps (FAT32's FSINFO); without one no search: it would read the whole FAT */
    si.free_mb = fs->free_clst <= fs->n_fatent - 2 ? (int32_t)((uint64_t)fs->free_clst * fs->csize / 2048u) : -1;
    si.counted = true;
}
static void look_task(void *arg) {
    (void)arg;
    FIL *f = ext_alloc(sizeof *f); FF_DIR *d = ext_alloc(sizeof *d), *d2 = ext_alloc(sizeof *d2); FILINFO *fi = ext_alloc(sizeof *fi);
    uint16_t dcw = 0; bool seen = false; int64_t own_w = 0;
    while (f && d && d2 && fi) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        if (!link_is_up()) { si.ok = false; seen = false; continue; }
        op_lock();
        if (!wake) wake = xSemaphoreCreateBinary();
        bool here = ask_state('?', 0) && shared() && (e.state & SDLK_CARD) && !(e.state & SDLK_PI) && !owning;
        bool off = dc_is_off();
        if (!here) { if (!owning) { si.ok = si.counted = false; seen = false; } }
        else if (!(e.state & SDLK_DC_BUSY) && !testplan_running()) {
            if (off) { play_off(&play, e.dcw); play_name[0] = 0; }
            if (!seen || e.dcw != dcw || own_w != last_write_us || (!si.counted && !dc_session_busy())) {
                if (!refresh()) {
                    uint16_t w = e.dcw; char b[64];
                    if (!off) {
                        size_t n = small_file(f, "OPENMENU/LASTDISC.TXT", b, 32);
                        if (play_file(&play, b, n, w)) {
                            char p[48], t[48] = ""; snprintf(p, sizeof p, "OPENMENU/SAVES/%s/TITLE.TXT", play.serial);
                            play_title(t, sizeof t, b, small_file(f, p, b, sizeof b));
                            strlcpy(play_name, t[0] ? t : play.serial, sizeof play_name);
                        } else play_name[0] = 0;
                    }
                    if (!seen || e.dcw != dcw || own_w != last_write_us) si.counted = false;
                    if (!si.counted && !dc_session_busy()) count_saves(d, d2, fi);
                    si.ok = true; seen = true; dcw = w; own_w = last_write_us;
                } else si.ok = false;
            }
        }
        xSemaphoreGive(op_lk);
    }
    task_ext_end();
}
void sdfs_start(void) { task_ext(look_task, "sdlook", 5120, NULL, 2, NULL); }

size_t sdfs_info_json(char *out, size_t cap) {
    int vs = 0, slot = 0, vmu = 0; unsigned long kb = 0; char t[48];
    vcard_info(&vs, t, sizeof t, &slot);
    if (si.ok) { strlcpy(t, play_name, sizeof t); slot = play.slot; }
    if (testplan_running()) { strlcpy(t, "dccheck (automatic test)", sizeof t); slot = 0; }
    bool st = vstore_usage(&vmu, &kb);
    return (size_t)snprintf(out, cap, "{\"run\":\"%s\",\"slot\":%d,\"sd\":%d,\"sdmb\":%ld,\"fl\":%d,\"flkb\":%ld}", t, slot, si.ok && si.counted ? si.saves : -1,
                            si.ok ? (long)si.free_mb : -1L, vs + vmu, st ? (long)kb : -1L);
}
