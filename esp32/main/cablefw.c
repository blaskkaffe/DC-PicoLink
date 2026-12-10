/*
 * Updating the cable over the link (fwup_model.h): whatever joins them (the stack's pins, UART or
 * USB), no BOOTSEL button. The page's .uf2 upload (web.c) lands here when the cable says it can
 * (hello.caps has fwup); else cableflash.c does it over the USB port as before.
 *   1. the .uf2 as it arrives becomes the image in memory (checked: RP2040, boot code, size);
 *   2. sent to the cable block by block, each answered (stop and wait, sent again when lost);
 *      the cable keeps it in the upper half of its flash and checks the whole copy;
 *   3. 'G': the cable copies it over its program and restarts (about 2 s, the only risky part);
 *   4. done when the cable's hello shows a new version.
 * Only the web server's task calls in here; answers arrive in the link task (cablefw_from_cable).
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "link_model.h"
#include "uf2_model.h"
#include "fwup_model.h"
#include "app.h"

static portMUX_TYPE mx = portMUX_INITIALIZER_UNLOCKED;
static fwup_send_t snd;
static volatile bool sending;
static fwup_img_t im;
static uint8_t blk[512]; static size_t bn;
static bool on;
static char version_before[48];

static void cable_version(char *out, size_t cap) {
    char ci[512]; link_cable_info(ci, sizeof ci);
    const char *v = strstr(ci, "hello.version ");
    out[0] = 0;
    if (!v) return;
    v += 14;
    size_t k = 0;
    while (v[k] && v[k] != '\n' && k + 1 < cap) { out[k] = v[k]; k++; }
    out[k] = 0;
}

bool cablefw_link_ok(void) {
    if (!link_is_up()) return false;
    char ci[512]; link_cable_info(ci, sizeof ci);
    const char *c = strstr(ci, "hello.caps ");
    if (!c) return false;
    const char *e = strchr(c, '\n');
    const char *f = strstr(c, "fwup");
    return f && (!e || f < e);
}

void cablefw_from_cable(const uint8_t *p, size_t n) {
    taskENTER_CRITICAL(&mx);
    if (sending) fwup_send_rx(&snd, p, n);
    taskEXIT_CRITICAL(&mx);
}

/* the upload in pieces; first == true for the first piece */
static size_t size_hint;
void cablefw_size_hint(size_t uf2_bytes) { size_hint = uf2_bytes; }

bool cablefw_feed(const uint8_t *p, size_t n, bool first) {
    if (first) {
        free(im.img);
        memset(&im, 0, sizeof im);
        bn = 0; on = true;
        /* a .uf2 carries 256 bytes of program per 512-byte block: with its size known, only that much */
        im.cap = FWUP_MAX;
        if (size_hint) { size_t c = ((size_hint / 2 + 8192) + 4095) & ~(size_t)4095; if (c < im.cap) im.cap = (uint32_t)c; }
        size_hint = 0;
        im.img = heap_caps_malloc(im.cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!im.img && im.cap > 256 * 1024) im.img = malloc(im.cap = 256 * 1024);
        if (!im.img) im.img = malloc(im.cap);
        if (!im.img) { im.bad = true; snprintf(im.err, sizeof im.err, "no memory for the image"); return false; }
        cable_version(version_before, sizeof version_before);
    }
    if (im.bad) return false;
    while (n) {
        size_t k = sizeof blk - bn; if (k > n) k = n;
        memcpy(blk + bn, p, k); bn += k; p += k; n -= k;
        if (bn == sizeof blk) {
            bn = 0;
            uint32_t addr, nblk;
            uf2_res_t r = uf2_parse(blk, &addr, &nblk);
            if (r == UF2_SKIP) continue;
            if (r != UF2_OK) { im.bad = true; snprintf(im.err, sizeof im.err, "%s", uf2_res_text(r)); return false; }
            fwup_img_block(&im, addr, blk + 32, uf2_u32(blk + 16));
            if (im.bad) return false;
        }
    }
    return true;
}

/* the end of the upload: send it, start it; the text for the page */
const char *cablefw_end(bool upload_ok) {
    static char m[200];
    const char *why = NULL;
    if (!on) return "cable update: nothing was sent";
    on = false;
    if (!upload_ok) why = "upload interrupted";
    else if (bn) why = "the file does not end on a whole UF2 block";
    else why = fwup_img_check(&im);
    if (why) {
        snprintf(m, sizeof m, "cable update: %s; the cable was not changed", why);
        free(im.img); im.img = NULL;
        say_line("%s", m);
        return m;
    }
    say_line("cable update: sending %lu KB to the cable over the link (%s); the Dreamcast link pauses now and then meanwhile",
             (unsigned long)(im.size >> 10), link_via());
    static uint8_t msg[FWUP_BLOCK + 16];
    taskENTER_CRITICAL(&mx);
    fwup_send_init(&snd, im.img, im.size);
    sending = true;
    taskEXIT_CRITICAL(&mx);
    int64_t t0 = esp_timer_get_time();
    uint32_t last_kb = 0;
    for (;;) {
        size_t k;
        int phase;
        uint32_t off;
        taskENTER_CRITICAL(&mx);
        k = fwup_send_next(&snd, msg, (uint64_t)esp_timer_get_time());
        phase = snd.phase; off = snd.off;
        taskEXIT_CRITICAL(&mx);
        if (phase >= FWS_DONE) break;
        for (int t = 0; k && t < 50 && !link_send(LINK_CH_FW, msg, k); t++) link_wait_room(20);   /* not taken: sent again after the wait */
        leds_update_mark();                                      /* the LEDs: white slow blink, don't unplug */
        if (phase == FWS_DATA && off / 32768u != last_kb) { last_kb = off / 32768u; say_line("cable update: %lu of %lu KB sent", (unsigned long)(off >> 10), (unsigned long)(im.size >> 10)); }
        vTaskDelay(1);
    }
    taskENTER_CRITICAL(&mx);
    sending = false;
    taskEXIT_CRITICAL(&mx);
    free(im.img); im.img = NULL;
    if (snd.phase == FWS_FAILED) {
        snprintf(m, sizeof m, "cable update: %s; the cable keeps its old firmware", snd.err);
        say_line("%s", m);
        return m;
    }
    /* the cable restarts: wait for its hello with the new version */
    char now_v[48] = "";
    int64_t t1 = esp_timer_get_time();
    bool back = false;
    while (esp_timer_get_time() - t1 < 120LL * 1000000) {   /* it came back after ~45 s once (field log 2026-12-09): give it time */
        vTaskDelay(pdMS_TO_TICKS(500));
        leds_update_mark();
        if (esp_timer_get_time() - t1 < 2LL * 1000000) continue;   /* the old hello may still be there */
        cable_version(now_v, sizeof now_v);
        if (link_is_up() && now_v[0] && strcmp(now_v, version_before)) { back = true; break; }
    }
    unsigned secs = (unsigned)((esp_timer_get_time() - t0) / 1000000);
    if (back) snprintf(m, sizeof m, "cable update: done in %u s; the cable now runs %s (was %s)", secs, now_v, version_before);
    else if (now_v[0] && link_is_up()) snprintf(m, sizeof m, "cable update: sent and started in %u s; the cable still says %s (the same build again?)", secs, now_v);
    else snprintf(m, sizeof m, "cable update: sent and started, but the cable has not come back in 2 minutes: unplug and plug in the power; if it stays dark, hold BOOTSEL while plugging in and copy the .uf2");
    say_line("%s", m);
    return m;
}
