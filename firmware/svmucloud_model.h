/*
 * openMenu's Serial VMU images in the cloud (host-compilable; needs cloudsync_model.h). The images are files of
 * the virtual SD card (vcard_model.h); only they go to the cloud: /OPENMENU/SAVES/<serial>/SLOT<1-5>.VMU. Not
 * LASTDISC.TXT (which game THIS console started: on another one it would back the wrong VMU up) and not the
 * settings.
 *
 *   DC-PicoLink saves/@<SERIAL>.SLOT<n>.VMU/SLOT<n>.VMU   the newest, ready for a real SD card
 *   DC-PicoLink saves/@<SERIAL>.SLOT<n>.VMU/old<k>.VMU    the last five (k = version % 5), so the folder stays small
 *   DC-PicoLink saves/@<SERIAL>.SLOT<n>.VMU/state.txt     written last (cs_state_t, with the game's title)
 * The key in the save store is the folder's name too ("@": no other save's key has it).
 *
 * Which way: cs_decide, as every save. Two things are the Serial VMU's own:
 *  - A game started from a slot plays on in the VMU, and openMenu copies the VMU back over that slot at its next
 *    start. A newer image from the cloud put there meanwhile would be written over without a word. So a slot in
 *    play (LASTDISC.TXT) takes nothing from the cloud; after the backup both sides have changed: a conflict.
 *  - A conflict: the image of this console goes up; the other one is put in a free slot of the same game, where
 *    openMenu offers it (Serial VMU Slots). No slot free: it stays in the cloud as old<k>.VMU.
 */
#pragma once
#include "cloudsync_model.h"
#include <strings.h>

#define SC_DIR   "OPENMENU/SAVES/"
#define SC_KEY   24
#define SC_PATH  64
#define SC_OLD   5u

static inline char sc__up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
/* "OPENMENU/SAVES/HDR-0000/SLOT1.VMU" -> "@HDR-0000.SLOT1.VMU"; false: not a file for the cloud */
static inline bool sc_key(const char *path, char key[SC_KEY]) {
    size_t d = sizeof SC_DIR - 1;
    if (strncasecmp(path, SC_DIR, d)) return false;
    const char *s = path + d, *e = strchr(s, '/');
    if (!e || e == s || e - s > SC_KEY - 1 - 11 || strlen(e + 1) != 9 || strncasecmp(e + 1, "SLOT", 4) || strcasecmp(e + 6, ".VMU") || e[5] < '1' || e[5] > '5') return false;
    size_t k = 0; key[k++] = '@';
    for (; s < e; s++) { char c = sc__up(*s); if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false; key[k++] = c; }
    key[k++] = '.';
    for (s = e + 1; *s; s++) key[k++] = sc__up(*s);
    key[k] = 0;
    return true;
}
/* and back; false: no such key (a folder somebody else made) */
static inline bool sc_path(const char *key, char path[SC_PATH]) {
    const char *dot = key[0] == '@' ? strchr(key, '.') : NULL;
    if (!dot || strlen(key) >= SC_KEY) return false;
    snprintf(path, SC_PATH, SC_DIR "%.*s/%s", (int)(dot - key - 1), key + 1, dot + 1);
    char k[SC_KEY];
    return sc_key(path, k) && !strcmp(k, key);
}
static inline int sc_slot(const char *key) { const char *d = strchr(key, '.'); return d ? d[5] - '0' : 0; }
static inline void sc_with_slot(const char *key, int slot, char out[SC_KEY]) { cs_cpy(out, SC_KEY, key); char *d = strchr(out, '.'); if (d) d[5] = (char)('0' + slot); }
static inline void sc_title_path(const char *key, char path[SC_PATH]) {
    const char *d = strchr(key, '.');
    snprintf(path, SC_PATH, SC_DIR "%.*s/TITLE.TXT", d ? (int)(d - key - 1) : 0, key + 1);
}
/* LASTDISC.TXT names this slot: "<serial>-<slot>", or "<serial>" alone for slot 1 (openMenu's parse_lastdisc) */
static inline bool sc_in_play(const char *key, const char *lastdisc, size_t n) {
    while (n && (lastdisc[n - 1] == '\n' || lastdisc[n - 1] == '\r' || lastdisc[n - 1] == ' ')) n--;
    const char *d = strchr(key, '.');
    if (!n || !d) return false;
    int slot = 1;
    if (n > 2 && lastdisc[n - 2] == '-' && lastdisc[n - 1] >= '1' && lastdisc[n - 1] <= '5') { slot = lastdisc[n - 1] - '0'; n -= 2; }
    return (size_t)(d - key - 1) == n && !strncasecmp(key + 1, lastdisc, n) && slot == sc_slot(key);
}

/* What the sync needs. HTTP-like results: 200.. fine, 404 not there, else an error (< 0: no answer).
   box_read: 1 read, 0 the box has none, -1 try later. box_write: false = not now (the Dreamcast uses the card). */
typedef struct {
    void *c;
    int (*get)(void *c, const char *key, const char *name, uint8_t *out, size_t cap, size_t *got);
    int (*put)(void *c, const char *key, const char *name, const void *d, size_t n);
    int (*box_read)(void *c, const char *key, uint8_t *b, size_t cap, uint32_t *size, uint32_t *ver, uint32_t *time);
    bool (*box_write)(void *c, const char *key, const uint8_t *d, uint32_t n, uint32_t time);
    bool (*box_has)(void *c, const char *key);
    bool (*in_play)(void *c, const char *key);
    void (*title_get)(void *c, const char *key, char *out, size_t cap);
    void (*title_set)(void *c, const char *key, const char *title);
    cs_side_t (*base_get)(void *c, const char *key);
    void (*base_set)(void *c, const char *key, uint32_t crc);
    const char *box_id;
} sc_io_t;
enum { SC_SAME = 0, SC_UP, SC_DOWN, SC_BOTH, SC_WAIT };       /* what sc_sync did (*did) */

static inline void sc__old(uint32_t ver, char n[16]) { snprintf(n, 16, "old%u.VMU", (unsigned)(ver % SC_OLD)); }
static inline int sc__upload(const sc_io_t *o, const char *key, const uint8_t *b, uint32_t size, uint32_t ver, uint32_t time) {
    char n[16]; int r;
    sc__old(ver, n);
    if ((r = o->put(o->c, key, n, b, size)) < 200 || r > 299) return r ? r : -1;
    if ((r = o->put(o->c, key, strchr(key, '.') + 1, b, size)) < 200 || r > 299) return r ? r : -1;
    cs_state_t s; memset(&s, 0, sizeof s);
    s.version = ver; s.time = time; s.size = size; s.crc = cs_crc32(b, size);
    cs_cpy(s.box, sizeof s.box, o->box_id);
    o->title_get(o->c, key, s.title, sizeof s.title);
    char t[240]; size_t tn = cs_state_build(&s, t, sizeof t);
    r = o->put(o->c, key, "state.txt", t, tn);
    return r >= 200 && r <= 299 ? 0 : r ? r : -1;
}
/* the image state.txt speaks of: its own copy first (the newest file may be half of the next version) */
static inline int sc__download(const sc_io_t *o, const char *key, const cs_state_t *s, uint8_t *b, size_t cap) {
    char n[16]; size_t got = 0; int r = 0;
    sc__old(s->version, n);
    for (int k = 0; k < 2; k++) {
        r = o->get(o->c, key, k ? strchr(key, '.') + 1 : n, b, cap, &got);
        if (r == 200 && got == s->size && cs_crc32(b, got) == s->crc) return 0;
        if (r != 200 && r != 404) return r ? r : -1;
    }
    return -2;                                                /* neither is what state.txt says: later */
}
/* one image; b: room for one (cap). 0 = done (see *did), else what went wrong */
static inline int sc_sync(const sc_io_t *o, const char *key, uint8_t *b, size_t cap, int *did) {
    uint32_t size = 0, ver = 0, time = 0; char t[241]; size_t got = 0;
    *did = SC_SAME;
    int h = o->box_read(o->c, key, b, cap, &size, &ver, &time);
    if (h < 0) return -3;
    cs_side_t box = { h > 0, h > 0 ? cs_crc32(b, size) : 0 };
    cs_state_t s; memset(&s, 0, sizeof s);
    int r = o->get(o->c, key, "state.txt", (uint8_t *)t, sizeof t - 1, &got);
    if (r == 200) { t[got] = 0; if (!cs_state_parse(t, got, &s) || !s.size || s.size > cap) r = 404; }
    else if (r != 404) return r ? r : -1;
    cs_side_t cloud = { r == 200, s.crc };
    uint32_t up = cloud.have && s.version >= ver ? s.version + 1 : ver;   /* two boxes count for themselves: past the cloud's */
    int what = cs_decide(box, cloud, o->base_get(o->c, key));
    if (what == CS_NOTHING) { if (box.have) o->base_set(o->c, key, box.crc); return 0; }
    if (what == CS_DOWNLOAD) {
        if (o->in_play(o->c, key)) { *did = SC_WAIT; return 0; }          /* the backup after the game settles it */
        if ((r = sc__download(o, key, &s, b, cap))) return r;
        if (!o->box_write(o->c, key, b, s.size, s.time)) return -3;
        if (s.title[0]) o->title_set(o->c, key, s.title);
        o->base_set(o->c, key, s.crc);
        *did = SC_DOWN;
        return 0;
    }
    if (what == CS_CONFLICT) {
        if (o->in_play(o->c, key)) { *did = SC_WAIT; return 0; }
        char k2[SC_KEY]; int n = 1;
        for (; n <= 5; n++) { sc_with_slot(key, n, k2); if (n != sc_slot(key) && !o->box_has(o->c, k2)) break; }
        if (n <= 5) {
            if ((r = sc__download(o, key, &s, b, cap))) return r;
            if (!o->box_write(o->c, k2, b, s.size, s.time)) return -3;
            /* from here a repeat (power cut) would find the cloud's image in the slot: it only takes one more */
            if (o->box_read(o->c, key, b, cap, &size, &ver, &time) <= 0 || cs_crc32(b, size) != box.crc) return -3;
        }
        *did = SC_BOTH;
    } else *did = SC_UP;
    if ((r = sc__upload(o, key, b, size, up, time))) return r;
    o->base_set(o->c, key, box.crc);
    return 0;
}
