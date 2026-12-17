/*
 * The SD card in the cable's slot, for the ESP32 (LINK_CH_SD): the web page reads and
 * writes the card's files (saves to and from a computer over Wi-Fi). The ESP32 runs the
 * FAT file system; the cable only moves 512-byte blocks.
 *
 * Shared, the Dreamcast first (SDLK_SHARE): the card always stays the Dreamcast's card. The
 * ESP32 reads blocks without taking it ('R' while not taken), between the Dreamcast's own
 * requests: whenever the Dreamcast waits for a block or a written block, it is served first
 * (SDLK_DC_WAITING), so browsing and copying from the page only slow down while it is busy.
 * Writing needs the card ('T' 1): one writer at a time, two FATs written at once would
 * corrupt it. The cable hands it over only when the Dreamcast has left it alone for
 * SDLK_DC_QUIET_US; while the ESP32 has it, the Dreamcast's reads are still served between the
 * ESP32's blocks (KallistiOS gives up on a block after ~70 ms: a traffic-log save in the middle
 * of dccheck's SD test failed its reads, Dec 2026), its writes wait (busy; the card does not
 * vanish) and the state says SDLK_DC_WANTS, so the ESP32 finishes
 * the file it is writing and gives the card back. It goes back by itself when the ESP32 is
 * silent for SDLK_IDLE_US (SDLK_WANT_IDLE_US while the Dreamcast waits).
 * The 'S' message carries the Dreamcast's write count: the ESP32 reads the FAT again after the
 * Dreamcast wrote.
 *
 * ESP32 -> cable                              cable -> ESP32
 *   'T' on:u8 ask:u8   take (1) / give back (0)  'S' state:u8 ask:u8 blocks:u32 dcw:u16 why:text
 *   'R' tag:u16 lba:u32 n:u8   read n blocks      'D' tag:u16 lba:u32 data[512]  (one per block)
 *   'W' tag:u16 lba:u32 data[512]  write         'E' tag:u16 lba:u32  (read/write failed)
 *   '?' ask:u8         state, please               'A' tag:u16 lba:u32  (written)
 * Integers little-endian. ask: the last 'T'/'?' number the cable has seen, so an answer to
 * this question is not mistaken for an older state message still on its way. state: bit0 a card is in the slot, bit1 the ESP32 has it,
 * bit2 the Dreamcast used it in the last SDLK_DC_QUIET_US, bit3 the Pi's dcsd serves it,
 * bit4 shared reads (this cable lets the ESP32 read without taking), bit5 the Dreamcast waits
 * for the card while the ESP32 has it. dcw: the Dreamcast's written blocks (wraps).
 * Host-compilable: tests/test_sdlink.c runs it, with FatFs on top, against a card image.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define SDLK_DC_QUIET_US   3000000u       /* the Dreamcast left the card alone this long */
/* the Dreamcast used the card in the last SDLK_DC_QUIET_US. The firmware keeps a deadline (deadline_model.h):
   `now - last < QUIET` on the raw time was true for 3 s after power-up and again every 71.6 minutes
   of a card the Dreamcast never touched (constant USB power, 2026-12-17) */
#ifndef SDLK_DC_RECENT
#define SDLK_DC_RECENT(now) ((uint32_t)((now) - SDLK_DC_LAST_US()) < SDLK_DC_QUIET_US)
#endif
#define SDLK_IDLE_US      60000000u       /* ESP32 silent this long: the card goes back */
#define SDLK_WANT_IDLE_US  5000000u       /* ... this long while the Dreamcast waits for it */
#define SDLK_MAX_RUN       16u            /* blocks per 'R' */

enum { SDLK_CARD = 1, SDLK_TAKEN = 2, SDLK_DC_BUSY = 4, SDLK_PI = 8, SDLK_SHARE = 16, SDLK_DC_WANTS = 32 };

static inline void sdlk_put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static inline uint32_t sdlk_get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* ---- cable side ----
 * The includer defines:
 *   SDLK_SEND(p, n)       queue one packet to the ESP32, false = no room (tried again later)
 *   SDLK_READ(lba, run, dst514) one block (run: more follow in order), false = failed
 *   SDLK_WRITE(lba, src512)     one block, done when it returns, false = failed
 *   SDLK_HAVE_CARD()      a card is in the slot and set up
 *   SDLK_BLOCKS()         its size in 512-byte blocks
 *   SDLK_PI()             the Pi's dcsd serves the Dreamcast's card
 *   SDLK_DC_LAST_US()     when the Dreamcast last used its SD card (time_us_32 clock)
 *   SDLK_TAKE() / SDLK_GIVE()  the ESP32 writes now (the Dreamcast's requests wait) / done
 *   SDLK_DC_WAITING()     the Dreamcast waits for a block or a write right now (served first)
 *   SDLK_DC_WRITES()      the Dreamcast's written blocks so far (uint16_t is enough)
 */
typedef struct {
    bool taken, say_state, wants;
    uint32_t dc_at_take;                      /* SDLK_DC_LAST_US() when taken: a later one = the Dreamcast wants it */
    uint8_t ask;                              /* the last question's number */
    uint32_t last_rx;                         /* ESP32's last message (taken only) */
    const char *why;                          /* why a take was refused */
    /* the one request in work */
    uint8_t op; uint16_t tag; uint32_t lba; uint8_t left;
    uint8_t wbuf[512];
    uint32_t reads, writes, errors;
} sdlk_cable_t;

#ifdef SDLK_SEND
static inline uint8_t sdlk_state(sdlk_cable_t *z, uint32_t now) {
    uint8_t s = 0;
    if (SDLK_HAVE_CARD()) s |= SDLK_CARD;
    if (z->taken) s |= SDLK_TAKEN;
    if (SDLK_DC_RECENT(now)) s |= SDLK_DC_BUSY;
    if (SDLK_PI()) s |= SDLK_PI;
    if (z->taken && SDLK_DC_LAST_US() != z->dc_at_take) s |= SDLK_DC_WANTS;
    return s | SDLK_SHARE;
}

static inline void sdlk_give(sdlk_cable_t *z) {
    if (!z->taken) return;
    z->taken = false; z->op = 0;
    SDLK_GIVE();
}

/* a packet from the ESP32; false = busy with the last request (the link holds it) */
static inline bool sdlk_cable_rx(sdlk_cable_t *z, const uint8_t *p, size_t n, uint32_t now) {
    if (!n) return true;
    if (z->op) return false;
    if (z->taken) z->last_rx = now;
    switch (p[0]) {
    case 'T':
        if (n < 2) return true;
        if (n > 2) z->ask = p[2];
        if (p[1]) {
            uint8_t s = sdlk_state(z, now);
            z->why = NULL;
            if (z->taken) {}
            else if (s & SDLK_PI) z->why = "the Pi's dcsd serves the SD card";
            else if (!(s & SDLK_CARD)) z->why = "no card in the slot";
            else if (s & SDLK_DC_BUSY) z->why = "the Dreamcast is using the card";
            else { z->taken = true; z->last_rx = now; z->dc_at_take = SDLK_DC_LAST_US(); z->wants = false; SDLK_TAKE(); }
        } else sdlk_give(z);
        z->say_state = true;
        return true;
    case '?': if (n > 1) z->ask = p[1]; z->say_state = true; return true;
    case 'R': case 'W':
        if (n < 7 || (p[0] == 'W' && n < 7 + 512)) return true;
        z->tag = (uint16_t)(p[1] | p[2] << 8);
        z->lba = sdlk_get32(p + 3);
        if (!z->taken && p[0] == 'W') { z->op = 'E'; z->left = 1; return true; }   /* writing needs the card: answered as failed */
        z->op = p[0];
        if (p[0] == 'R') { z->left = n > 7 ? p[7] : 1; if (!z->left || z->left > SDLK_MAX_RUN) z->left = 1; }
        else { memcpy(z->wbuf, p + 7, 512); z->left = 1; }
        return true;
    default:
        return true;
    }
}

/* call often: answers, one block at a time; gives the card back if the ESP32 went quiet */
static inline void sdlk_cable_poll(sdlk_cable_t *z, uint32_t now) {
    bool w = z->taken && SDLK_DC_LAST_US() != z->dc_at_take;
    if (w != z->wants) { z->wants = w; z->say_state = true; }       /* tell the ESP32 at once: it finishes and gives back */
    if (z->taken && !z->op && (uint32_t)(now - z->last_rx) > (w ? SDLK_WANT_IDLE_US : SDLK_IDLE_US)) { sdlk_give(z); z->say_state = true; }
    if (z->taken && !SDLK_HAVE_CARD()) { sdlk_give(z); z->say_state = true; }
    if (z->say_state) {
        uint8_t m[80] = { 'S', sdlk_state(z, now), z->ask };
        sdlk_put32(m + 3, SDLK_HAVE_CARD() ? SDLK_BLOCKS() : 0);
        uint16_t dcw = (uint16_t)SDLK_DC_WRITES();
        m[7] = (uint8_t)dcw; m[8] = (uint8_t)(dcw >> 8);
        size_t k = 9;
        if (z->why) { size_t l = strlen(z->why); if (l > sizeof m - 9) l = sizeof m - 9; memcpy(m + 9, z->why, l); k += l; }
        if (SDLK_SEND(m, k)) z->say_state = false;
        return;
    }
    if (!z->op) return;
    static uint8_t m[7 + 514];
    m[1] = (uint8_t)z->tag; m[2] = (uint8_t)(z->tag >> 8);
    sdlk_put32(m + 3, z->lba);
    if (z->op == 'E') {
        m[0] = 'E';
        if (SDLK_SEND(m, 7)) z->op = 0;
        return;
    }
    if (z->op == 'R') {
        if (SDLK_DC_WAITING()) return;                     /* the Dreamcast first: this block after its request (also while taken: its reads go on) */
        bool ok = SDLK_HAVE_CARD() && SDLK_READ(z->lba, z->left > 1, m + 7);
        m[0] = ok ? 'D' : 'E';
        if (!SDLK_SEND(m, ok ? 7 + 512 : 7)) return;   /* read again next time: no room */
        if (ok) z->reads++; else z->errors++;
        if (!ok || --z->left == 0) { z->op = 0; return; }
        z->lba++;
        return;
    }
    /* 'W': write once, then answer (kept until the answer is queued) */
    if (z->op == 'W') {
        if (SDLK_DC_WAITING()) return;                     /* a Dreamcast read waits: it first, this block right after */
        bool ok = z->taken && SDLK_WRITE(z->lba, z->wbuf);
        if (ok) z->writes++; else z->errors++;
        z->op = ok ? 'a' : 'E';
    }
    if (z->op == 'a') { m[0] = 'A'; if (SDLK_SEND(m, 7)) z->op = 0; }
}
#endif

/* ---- ESP32 side: answers into the request it waits for ---- */
typedef struct {
    uint8_t state, ask; uint32_t blocks; char why[72]; uint32_t state_seq; uint16_t dcw;
    /* the request waited for */
    uint16_t tag; uint32_t lba0; uint8_t n, got; uint8_t *dst;
    bool failed, written;
} sdlk_esp_t;

/* one packet from the cable; true = the waited-for request moved on (wake the waiter) */
static inline bool sdlk_esp_rx(sdlk_esp_t *e, const uint8_t *p, size_t n) {
    if (!n) return false;
    if (p[0] == 'S' && n >= 7) {
        e->state = p[1]; e->ask = p[2]; e->blocks = sdlk_get32(p + 3);
        size_t o = 7;
        if ((e->state & SDLK_SHARE) && n >= 9) { e->dcw = (uint16_t)(p[7] | p[8] << 8); o = 9; }   /* older cables: no count */
        size_t l = n - o; if (l > sizeof e->why - 1) l = sizeof e->why - 1;
        memcpy(e->why, p + o, l); e->why[l] = 0;
        e->state_seq++;
        return true;
    }
    if (n < 7) return false;
    uint16_t tag = (uint16_t)(p[1] | p[2] << 8);
    uint32_t lba = sdlk_get32(p + 3);
    if (tag != e->tag) return false;                 /* an old answer (timed out) */
    if (p[0] == 'E') { e->failed = true; return true; }
    if (p[0] == 'A') { e->written = true; return true; }
    if (p[0] == 'D' && n >= 7 + 512 && e->dst && e->got < e->n && lba == e->lba0 + e->got) {
        memcpy(e->dst + 512u * e->got, p + 7, 512);
        e->got++;
        return true;
    }
    return false;
}
