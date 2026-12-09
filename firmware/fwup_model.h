/*
 * The cable's firmware over the link (LINK_CH_FW): the ESP32 sends the new image, the cable keeps
 * it in the upper half of its flash, checks it, and only then copies it over its own program and
 * restarts. No USB, no BOOTSEL button: the stack's pins are enough. Host-compilable; both sides
 * and a flash that behaves like NOR flash are in firmware/tests/test_fwup.c.
 *
 * Messages (first byte, then little-endian fields):
 *   ESP32 -> cable  'B' size crc32   begin (forgets an earlier transfer)
 *                   'D' off data     a block: off a multiple of FWUP_BLOCK, data a multiple of 256 bytes
 *                   'E'              all sent: check the copy
 *                   'G'              copy it over the program and restart
 *   cable -> ESP32  'b' st / 'a' off st / 'e' st crc32 / 'g' st
 * The link drops a damaged packet and never resends it, so the ESP32 sends each message until its
 * answer comes (stop and wait). Every message can arrive twice; each is safe to do again: a block
 * at the start of a sector erases that sector, and the blocks after it are sent only after it.
 *
 * Risk: only while the copy runs (about 2 s, interrupts off, nothing else runs): power lost then
 * leaves a half-written program, and the cable needs BOOTSEL once. Before that, a stop anywhere
 * leaves the running firmware as it was.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#define FWUP_STAGE    0x100000u        /* flash offset of the kept copy: the upper MiB of 2 MiB */
#define FWUP_MAX      (512u * 1024u)   /* biggest image (copy_to_ram: it must fit RAM anyway) */
#define FWUP_BLOCK    1024u
#define FWUP_SECTOR   4096u
#define FWUP_PAGE     256u
#define FWUP_TRIES    20
#define FWUP_WAIT_US  1500000u         /* an answer within this (an erase takes up to ~400 ms) */

enum { FWUP_OK = 0, FWUP_E_SIZE, FWUP_E_STATE, FWUP_E_RANGE, FWUP_E_VERIFY, FWUP_E_CRC };

static inline const char *fwup_st_text(int st) {
    switch (st) {
    case FWUP_OK: return "ok";
    case FWUP_E_SIZE: return "the image is too big or empty";
    case FWUP_E_STATE: return "the cable lost the transfer (it restarted?)";
    case FWUP_E_RANGE: return "a block outside the image";
    case FWUP_E_VERIFY: return "the cable's flash did not take a block";
    case FWUP_E_CRC: return "the kept copy does not match (damaged on the way)";
    default: return "unknown answer";
    }
}

static inline void fwup_le32(uint8_t *o, uint32_t v) { o[0] = (uint8_t)v; o[1] = (uint8_t)(v >> 8); o[2] = (uint8_t)(v >> 16); o[3] = (uint8_t)(v >> 24); }
static inline uint32_t fwup_rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* zlib's CRC-32 */
static inline uint32_t fwup_crc32(uint32_t c, const uint8_t *p, size_t n) {
    c = ~c;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); }
    return ~c;
}

/* the RP2040 boot ROM's check of boot2 (the first 256 bytes): CRC-32 MSB first, no final xor */
static inline bool fwup_boot2_ok(const uint8_t *img, uint32_t size) {
    if (size < 256) return false;
    uint32_t c = 0xFFFFFFFFu;
    for (int i = 0; i < 252; i++) {
        c ^= (uint32_t)img[i] << 24;
        for (int k = 0; k < 8; k++) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : c << 1;
    }
    return c == fwup_rd32(img + 252);
}

/* ---- the cable ---- */
typedef struct {
    void (*erase)(void *ctx, uint32_t off);                                 /* one sector */
    void (*program)(void *ctx, uint32_t off, const uint8_t *p, uint32_t n); /* whole pages, erased before */
    const uint8_t *(*read)(void *ctx, uint32_t off);                        /* the flash as it is now */
    void *ctx;
} fwup_flash_t;

typedef struct {
    uint32_t size, crc;
    bool begun, staged, go;
    uint32_t blocks;               /* blocks written (counted again when sent again) */
} fwup_cable_t;

static inline uint32_t fwup_flash_crc(const fwup_flash_t *f, uint32_t off, uint32_t n) {
    uint32_t c = 0;
    for (uint32_t i = 0; i < n; i += FWUP_SECTOR) {
        uint32_t k = n - i < FWUP_SECTOR ? n - i : FWUP_SECTOR;
        c = fwup_crc32(c, f->read(f->ctx, off + i), k);
    }
    return c;
}

/* a message from the ESP32; the answer goes to out (at most 16 bytes), its length returned */
static inline size_t fwup_cable_rx(fwup_cable_t *c, const fwup_flash_t *f, const uint8_t *p, size_t n, uint8_t *out) {
    if (!n) return 0;
    switch (p[0]) {
    case 'B': {
        if (n < 9) return 0;
        uint32_t size = fwup_rd32(p + 1), crc = fwup_rd32(p + 5);
        out[0] = 'b';
        if (!size || size > FWUP_MAX) { c->begun = false; out[1] = FWUP_E_SIZE; return 2; }
        c->size = size; c->crc = crc; c->begun = true; c->staged = false; c->go = false; c->blocks = 0;
        out[1] = FWUP_OK;
        return 2;
    }
    case 'D': {
        if (n < 5) return 0;
        uint32_t off = fwup_rd32(p + 1), k = (uint32_t)(n - 5);
        out[0] = 'a'; fwup_le32(out + 1, off);
        int st = FWUP_OK;
        if (!c->begun) st = FWUP_E_STATE;
        else if (off % FWUP_BLOCK || !k || k > FWUP_BLOCK || k % FWUP_PAGE || off >= c->size || off + k > ((c->size + FWUP_PAGE - 1) / FWUP_PAGE) * FWUP_PAGE) st = FWUP_E_RANGE;
        else {
            c->staged = false;
            if (off % FWUP_SECTOR == 0) f->erase(f->ctx, FWUP_STAGE + off);
            f->program(f->ctx, FWUP_STAGE + off, p + 5, k);
            if (memcmp(f->read(f->ctx, FWUP_STAGE + off), p + 5, k)) st = FWUP_E_VERIFY;
            else c->blocks++;
        }
        out[5] = (uint8_t)st;
        return 6;
    }
    case 'E': {
        out[0] = 'e';
        uint32_t crc = c->begun ? fwup_flash_crc(f, FWUP_STAGE, c->size) : 0;
        int st = !c->begun ? FWUP_E_STATE : crc != c->crc ? FWUP_E_CRC : FWUP_OK;
        c->staged = st == FWUP_OK;
        out[1] = (uint8_t)st; fwup_le32(out + 2, crc);
        return 6;
    }
    case 'G':
        out[0] = 'g';
        out[1] = c->staged ? FWUP_OK : FWUP_E_STATE;
        c->go = c->staged;               /* the caller answers, then calls fwup_copy */
        return 2;
    default:
        return 0;
    }
}

/* the kept copy over the program (offset 0), sector by sector through buf (FWUP_SECTOR bytes in
   RAM), checked; true = the program is the new one. On the cable: interrupts off, core1 stopped,
   this code and everything it calls in RAM. */
static inline bool fwup_copy(const fwup_flash_t *f, const fwup_cable_t *c, uint8_t *buf) {
    uint32_t n = (c->size + FWUP_SECTOR - 1) / FWUP_SECTOR * FWUP_SECTOR;
    for (int attempt = 0; attempt < 3; attempt++) {
        for (uint32_t s = 0; s < n; s += FWUP_SECTOR) {
            const uint8_t *src = f->read(f->ctx, FWUP_STAGE + s);
            for (uint32_t i = 0; i < FWUP_SECTOR; i++) buf[i] = src[i];       /* no memcpy: it may live in flash */
            f->erase(f->ctx, s);
            f->program(f->ctx, s, buf, FWUP_SECTOR);
        }
        if (fwup_flash_crc(f, 0, c->size) == c->crc) return true;
    }
    return false;
}

/* ---- the ESP32 ---- */
enum { FWS_BEGIN, FWS_DATA, FWS_END, FWS_GO, FWS_DONE, FWS_FAILED };

typedef struct {
    const uint8_t *img; uint32_t size, crc;
    int phase;
    uint32_t off;                  /* the block being sent */
    int tries;
    uint64_t sent_at;
    bool waiting;
    uint32_t resent;               /* messages sent again (answers lost) */
    bool unsure;                   /* done, but the 'g' was lost: the cable's next hello must show the new version */
    char err[80];
} fwup_send_t;

/* img: the whole image from flash offset 0, padded to whole pages (0xFF) */
static inline void fwup_send_init(fwup_send_t *s, const uint8_t *img, uint32_t size) {
    memset(s, 0, sizeof *s);
    s->img = img; s->size = size; s->crc = fwup_crc32(0, img, size);
}

static inline void fwup_fail(fwup_send_t *s, const char *why) {
    if (s->phase == FWS_FAILED) return;
    s->phase = FWS_FAILED;
    snprintf(s->err, sizeof s->err, "%s", why);
}

/* the message to send now (into out, FWUP_BLOCK + 8 bytes), 0 = nothing now (waiting for the
   answer, or done) */
static inline size_t fwup_send_next(fwup_send_t *s, uint8_t *out, uint64_t now) {
    if (s->phase >= FWS_DONE) return 0;
    if (s->waiting) {
        if (now - s->sent_at < FWUP_WAIT_US) return 0;
        if (++s->tries >= FWUP_TRIES) {
            if (s->phase == FWS_GO) { s->phase = FWS_DONE; s->unsure = true; return 0; }   /* restarting: the hello tells */
            fwup_fail(s, "the cable stopped answering"); return 0;
        }
        s->resent++;
    } else s->tries = 0;
    s->waiting = true; s->sent_at = now;
    switch (s->phase) {
    case FWS_BEGIN: out[0] = 'B'; fwup_le32(out + 1, s->size); fwup_le32(out + 5, s->crc); return 9;
    case FWS_DATA: {
        uint32_t k = s->size - s->off < FWUP_BLOCK ? s->size - s->off : FWUP_BLOCK;
        uint32_t kp = (k + FWUP_PAGE - 1) / FWUP_PAGE * FWUP_PAGE;
        out[0] = 'D'; fwup_le32(out + 1, s->off);
        memcpy(out + 5, s->img + s->off, k);
        memset(out + 5 + k, 0xFF, kp - k);
        return 5 + kp;
    }
    case FWS_END: out[0] = 'E'; return 1;
    case FWS_GO: out[0] = 'G'; return 1;
    }
    return 0;
}

/* an answer from the cable */
static inline void fwup_send_rx(fwup_send_t *s, const uint8_t *p, size_t n) {
    if (!n || s->phase >= FWS_DONE || !s->waiting) return;
    char m[80];
    switch (p[0]) {
    case 'b':
        if (s->phase != FWS_BEGIN || n < 2) return;
        if (p[1]) { snprintf(m, sizeof m, "the cable refused: %s", fwup_st_text(p[1])); fwup_fail(s, m); return; }
        s->phase = FWS_DATA; s->off = 0; s->waiting = false;
        return;
    case 'a':
        if (s->phase != FWS_DATA || n < 6 || fwup_rd32(p + 1) != s->off) return;     /* an old answer */
        if (p[5]) { snprintf(m, sizeof m, "block at %lu: %s", (unsigned long)s->off, fwup_st_text(p[5])); fwup_fail(s, m); return; }
        s->off += FWUP_BLOCK; s->waiting = false;
        if (s->off >= s->size) s->phase = FWS_END;
        return;
    case 'e':
        if (s->phase != FWS_END || n < 6) return;
        if (p[1]) { snprintf(m, sizeof m, "check: %s", fwup_st_text(p[1])); fwup_fail(s, m); return; }
        s->phase = FWS_GO; s->waiting = false;
        return;
    case 'g':
        if (s->phase != FWS_GO || n < 2) return;
        if (p[1] == FWUP_E_STATE && s->tries > 0) {     /* G went out more than once: the first one started the copy, */
            s->phase = FWS_DONE; s->waiting = false;      /* this answer is from the new firmware, which knows no transfer */
            s->unsure = true;
            return;
        }
        if (p[1]) { snprintf(m, sizeof m, "start: %s", fwup_st_text(p[1])); fwup_fail(s, m); return; }
        s->phase = FWS_DONE; s->waiting = false;
        return;
    }
}

/* ---- the image out of a .uf2 (ESP32) ---- */
typedef struct { uint8_t *img; uint32_t cap, size; uint32_t blocks; bool bad; char err[64]; } fwup_img_t;

/* one 512-byte UF2 block (uf2_model.h's checks first: magic, family, flash range) */
static inline void fwup_img_block(fwup_img_t *m, uint32_t addr, const uint8_t *data, uint32_t len) {
    if (m->bad) return;
    uint32_t off = addr - 0x10000000u;
    if (addr < 0x10000000u || len > 476 || off + len > m->cap) { m->bad = true; snprintf(m->err, sizeof m->err, "a block outside the first %lu KB", (unsigned long)(m->cap >> 10)); return; }
    if (off + len > m->size) {
        memset(m->img + m->size, 0xFF, off > m->size ? off - m->size : 0);
        m->size = off + len;
    }
    memcpy(m->img + off, data, len);
    m->blocks++;
}

/* the image is complete and an RP2040 program: NULL, else why not */
static inline const char *fwup_img_check(fwup_img_t *m) {
    if (m->bad) return m->err;
    if (!m->blocks || m->size < 256) return "no program in the file";
    if (!fwup_boot2_ok(m->img, m->size)) return "not an RP2040 program for flash (its boot code does not check out)";
    uint32_t padded = (m->size + FWUP_PAGE - 1) / FWUP_PAGE * FWUP_PAGE;
    if (padded > m->cap || padded > FWUP_MAX) return "the program is too big";
    memset(m->img + m->size, 0xFF, padded - m->size);
    m->size = padded;
    return NULL;
}
