/*
 * The cable's answers to dc1 messages on the ESP32 link (host-compilable).
 * Language: 04-control-channel.md (docs repo). Keys this cable knows:
 *
 *   get hello                 -> hello.kind cable, .name, .version, .api, .caps
 *   get link.mode             -> serial | spi | offline       (what the DC is using now)
 *   get link.serial.baud      -> the host-side rate last set (0 = none yet)
 *   get link.serial.wire      -> the rate on the wire (may follow the DC: auto-baud)
 *   set link.serial.baud N    -> like a USB host changing the line coding
 *   get link.force / set link.force auto|serial|spi|w5500|sd
 *   get link.route            -> where serial / network traffic goes: "usb" or "esp32"
 *   get link.slot             -> none | empty | card | fault   the SD card reader on the cable: not found, no card in it,
 *                                card, a card that cannot be used or had read/write errors in the last 10 s
 *   get link.sd               -> none | ready <src> | active <src>   the Dreamcast's SD card: here, or used in the
 *                                last 3 s; src: card (in the slot), esp32 (its virtual card) or pi
 *   get link.*                -> all of the above
 *   get/set w5500.miso.delay N -> PIO cycles (4 ns) the W5500's MISO bit waits after the Dreamcast's
 *                                rising clock edge, 0..15 (0: as built). For dccheck's MISO timing sweep.
 *   get/set w5500.miso.sync on|off -> the clock pin's input synchronizer (off: answers 2 cycles sooner)
 *   get/set w5500.miso.edge rise|fall -> when the next MISO bit goes out: right after the rising edge
 *                                (as built) or at the falling edge, as a real W5500
 *   get/set w5500.miso.drive 2|4|8|12 -> the MISO pin's drive strength in mA (default 4)
 *   get/set w5500.miso.slew slow|fast -> its slew rate (default slow); the pin is also serial TX and SD
 *                                DAT0: a test setting, back to 4 mA slow 30 s after the last change
 *   get w5500.*               -> all five
 *
 * Unknown keys answer "err <key> unknown"; a message without the "dc1" first line
 * gets no answer (rule of the language).
 */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include "link_model.h"

typedef struct {
    /* read by the handler */
    const char *version;
    int mode;              /* 0 serial, 1 spi, 2 offline (dcmode.h order) */
    uint32_t baud, wire;
    uint8_t force;         /* 0 auto .. 4 sd (FORCE_* order) */
    const char *route_ser, *route_eth;
    uint8_t sd;            /* 0 none, 1 ready, 2 active */
    uint8_t slot;          /* 0 no reader found, 1 reader without a card, 2 card, 3 fault */
    const char *sd_src;    /* "card", "esp32", "pi" */
    /* written by the handler (the caller applies them) */
    uint32_t set_baud;     /* 0 = no change asked */
    uint8_t set_force;     /* 0xFF = no change asked */
    bool call_update;      /* "call link.update": restart into the USB bootloader (UF2 drive), for
                              an update without reaching the BOOTSEL button */
    uint8_t miso_delay;    /* read and written: the W5500 MISO timing (spi_slave.c w5_set_miso) */
    bool miso_sync;
    bool miso_fall;        /* w5500.miso.edge fall */
    uint8_t miso_ma;       /* w5500.miso.drive: 2, 4, 8 or 12 */
    bool miso_fast;        /* w5500.miso.slew fast */
    bool set_miso;         /* written: apply miso_delay / miso_sync */
} cable_api_t;

static const char *const cable_force_names[] = { "auto", "serial", "spi", "w5500", "sd" };
static const char *const cable_mode_names[] = { "serial", "spi", "offline" };

typedef struct { char *p; size_t cap, n; } cable_out_t;

static inline void cable_put(cable_out_t *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#include <stdarg.h>
static inline void cable_put(cable_out_t *o, const char *fmt, ...) {
    if (o->n >= o->cap) return;
    va_list ap; va_start(ap, fmt);
    int k = vsnprintf(o->p + o->n, o->cap - o->n, fmt, ap);
    va_end(ap);
    if (k < 0) return;
    o->n += (size_t)k < o->cap - o->n ? (size_t)k : o->cap - o->n - 1;
}

static inline void cable_get(cable_api_t *s, cable_out_t *o, const char *k, size_t kl) {
#define KEY(x) (kl == sizeof(x) - 1 && memcmp(k, x, kl) == 0)
    bool all = KEY("link.*"), w5 = KEY("w5500.*");
    if (w5 || KEY("w5500.miso.delay")) cable_put(o, "ok w5500.miso.delay %u\n", (unsigned)s->miso_delay);
    if (w5 || KEY("w5500.miso.sync")) cable_put(o, "ok w5500.miso.sync %s\n", s->miso_sync ? "on" : "off");
    if (w5 || KEY("w5500.miso.edge")) cable_put(o, "ok w5500.miso.edge %s\n", s->miso_fall ? "fall" : "rise");
    if (w5 || KEY("w5500.miso.drive")) cable_put(o, "ok w5500.miso.drive %u\n", (unsigned)s->miso_ma);
    if (w5 || KEY("w5500.miso.slew")) cable_put(o, "ok w5500.miso.slew %s\n", s->miso_fast ? "fast" : "slow");
    if (w5 || KEY("w5500.miso.delay") || KEY("w5500.miso.sync") || KEY("w5500.miso.edge") || KEY("w5500.miso.drive") ||
        KEY("w5500.miso.slew")) return;
    if (KEY("hello")) {
        cable_put(o, "ok hello.kind cable\nok hello.name DC-PicoLink\nok hello.version %s\nok hello.api 1\nok hello.caps api,link,fwup\n", s->version);
        return;
    }
    bool any = false;
    if (all || KEY("link.mode")) { cable_put(o, "ok link.mode %s\n", cable_mode_names[s->mode < 3 ? s->mode : 2]); any = true; }
    if (all || KEY("link.serial.baud")) { cable_put(o, "ok link.serial.baud %lu\n", (unsigned long)s->baud); any = true; }
    if (all || KEY("link.serial.wire")) { cable_put(o, "ok link.serial.wire %lu\n", (unsigned long)s->wire); any = true; }
    if (all || KEY("link.force")) { cable_put(o, "ok link.force %s\n", cable_force_names[s->force < 5 ? s->force : 0]); any = true; }
    if (all || KEY("link.route")) { cable_put(o, "ok link.route serial=%s network=%s\n", s->route_ser, s->route_eth); any = true; }
    if (all || KEY("link.slot")) { cable_put(o, "ok link.slot %s\n", s->slot == 3 ? "fault" : s->slot == 2 ? "card" : s->slot ? "empty" : "none"); any = true; }
    if (all || KEY("link.sd")) { if (s->sd) cable_put(o, "ok link.sd %s %s\n", s->sd == 2 ? "active" : "ready", s->sd_src ? s->sd_src : "card"); else cable_put(o, "ok link.sd none\n"); any = true; }
    if (!any) cable_put(o, "err %.*s unknown\n", (int)kl, k);
#undef KEY
}

static inline void cable_set(cable_api_t *s, cable_out_t *o, const char *a, size_t al) {
    const char *sp = memchr(a, ' ', al);
    if (!sp) { cable_put(o, "err %.*s bad\n", (int)al, a); return; }
    size_t kl = (size_t)(sp - a);
    const char *v = sp + 1; size_t vl = al - kl - 1;
    char val[24];
    if (vl >= sizeof val) { cable_put(o, "err %.*s range\n", (int)kl, a); return; }
    memcpy(val, v, vl); val[vl] = 0;
    if (kl == 16 && memcmp(a, "link.serial.baud", 16) == 0) {
        char *e; unsigned long b = strtoul(val, &e, 10);
        if (*e || b < 300 || b > 1562500) { cable_put(o, "err link.serial.baud range\n"); return; }
        s->set_baud = (uint32_t)b; s->baud = (uint32_t)b;
        cable_put(o, "ok link.serial.baud %lu\n", b);
    } else if (kl == 10 && memcmp(a, "link.force", 10) == 0) {
        for (uint8_t i = 0; i < 5; i++)
            if (strcmp(val, cable_force_names[i]) == 0) {
                s->set_force = i; s->force = i;
                cable_put(o, "ok link.force %s\n", val);
                return;
            }
        cable_put(o, "err link.force range\n");
    } else if (kl == 16 && memcmp(a, "w5500.miso.delay", 16) == 0) {
        char *e; unsigned long d = strtoul(val, &e, 10);
        if (*e || !val[0] || d > 15) { cable_put(o, "err w5500.miso.delay range\n"); return; }
        s->miso_delay = (uint8_t)d; s->set_miso = true;
        cable_put(o, "ok w5500.miso.delay %lu\n", d);
    } else if (kl == 15 && memcmp(a, "w5500.miso.sync", 15) == 0) {
        if (strcmp(val, "on") && strcmp(val, "off")) { cable_put(o, "err w5500.miso.sync range\n"); return; }
        s->miso_sync = val[1] == 'n'; s->set_miso = true;
        cable_put(o, "ok w5500.miso.sync %s\n", val);
    } else if (kl == 15 && memcmp(a, "w5500.miso.edge", 15) == 0) {
        if (strcmp(val, "rise") && strcmp(val, "fall")) { cable_put(o, "err w5500.miso.edge range\n"); return; }
        s->miso_fall = val[0] == 'f'; s->set_miso = true;
        cable_put(o, "ok w5500.miso.edge %s\n", val);
    } else if (kl == 16 && memcmp(a, "w5500.miso.drive", 16) == 0) {
        if (strcmp(val, "2") && strcmp(val, "4") && strcmp(val, "8") && strcmp(val, "12")) { cable_put(o, "err w5500.miso.drive range\n"); return; }
        s->miso_ma = (uint8_t)atoi(val); s->set_miso = true;
        cable_put(o, "ok w5500.miso.drive %s\n", val);
    } else if (kl == 15 && memcmp(a, "w5500.miso.slew", 15) == 0) {
        if (strcmp(val, "slow") && strcmp(val, "fast")) { cable_put(o, "err w5500.miso.slew range\n"); return; }
        s->miso_fast = val[0] == 'f'; s->set_miso = true;
        cable_put(o, "ok w5500.miso.slew %s\n", val);
    } else if ((kl == 9 && memcmp(a, "link.mode", 9) == 0) || (kl == 16 && memcmp(a, "link.serial.wire", 16) == 0) ||
               (kl == 10 && memcmp(a, "link.route", 10) == 0)) {
        cable_put(o, "err %.*s readonly\n", (int)kl, a);
    } else {
        cable_put(o, "err %.*s unknown\n", (int)kl, a);
    }
}

/* Answer one dc1 message. Returns the length of the answer in out (0 = no answer). */
static inline size_t cable_api_handle(cable_api_t *s, const char *msg, size_t n, char *out, size_t cap) {
    cable_out_t o = { out, cap, 0 };
    const char *p = msg, *end = msg + n, *line; size_t len;
    s->set_baud = 0; s->set_force = 0xFF; s->call_update = false; s->set_miso = false;
    if (!link_next_line(&p, end, &line, &len) || !(len == 3 && memcmp(line, "dc1", 3) == 0)) return 0;
    cable_put(&o, "dc1\n");
    while (link_next_line(&p, end, &line, &len)) {
        const char *rest;
        if (len == 0) continue;
        if (link_word(line, len, "id", &rest)) cable_put(&o, "%.*s\n", (int)len, line);
        else if (link_word(line, len, "get", &rest)) cable_get(s, &o, rest, len - (size_t)(rest - line));
        else if (link_word(line, len, "set", &rest)) cable_set(s, &o, rest, len - (size_t)(rest - line));
        else if (link_word(line, len, "call", &rest)) {
            const char *sp = memchr(rest, ' ', len - (size_t)(rest - line));
            size_t kl = sp ? (size_t)(sp - rest) : len - (size_t)(rest - line);
            if (kl == 11 && memcmp(rest, "link.update", 11) == 0) { s->call_update = true; cable_put(&o, "ok link.update\n"); }
            else cable_put(&o, "err %.*s unknown\n", (int)kl, rest);
        }
        /* other line types (ok/err/ev from a peer, later additions): ignored */
    }
    return o.n;
}
