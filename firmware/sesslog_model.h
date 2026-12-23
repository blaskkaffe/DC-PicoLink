/*
 * The testing session's log kept in flash, so it survives the box losing power (it is powered by
 * the Dreamcast: every Dreamcast restart is a box restart; owner, 2026-12-12). Host-testable:
 * tests/test_sesslog.c (power cuts at every step).
 *
 * A ring of 4 KB sectors. Each sector starts with a 16-byte header: "DCSL", seq, ~seq, 0. seq
 * goes up by one per sector, so the newest sector is the one with the highest seq and the oldest
 * kept is nsect - 1 before it. Text follows the header; the end of the text in a sector is its last
 * byte that is not 0xFF (the text never holds 0xFF: it is written as '?'). A power cut while
 * writing loses at most the bytes being written; one during an erase or a header write leaves a
 * sector without a valid header, which is skipped.
 *
 * Needs <stdint.h>, <stdbool.h>, <string.h>.
 */
#pragma once

#define SL_SECT 4096u
#define SL_HDR 16u
#define SL_MAGIC 0x4C534344u   /* "DCSL" little-endian */

typedef struct {
    int (*rd)(void *ctx, uint32_t addr, void *p, uint32_t n);
    int (*wr)(void *ctx, uint32_t addr, const void *p, uint32_t n);
    int (*er)(void *ctx, uint32_t addr);                      /* one sector */
    void *ctx;
    uint32_t nsect;
    bool have;            /* a sector is being written */
    uint32_t cur, off;    /* that sector, and where its text ends */
    uint32_t seq;         /* its seq */
    uint32_t ahead;       /* how many sectors after cur are erased (with no header yet) */
} sl_t;

static inline bool sl__hdr(sl_t *s, uint32_t sec, uint32_t *seq) {
    uint32_t h[4];
    if (s->rd(s->ctx, sec * SL_SECT, h, sizeof h)) return false;
    if (h[0] != SL_MAGIC || h[1] != ~h[2]) return false;
    *seq = h[1];
    return true;
}

/* where the text in sector sec ends (SL_HDR when empty) */
static inline uint32_t sl__end(sl_t *s, uint32_t sec) {
    uint8_t b[256];
    for (uint32_t at = SL_SECT; at > SL_HDR; ) {
        uint32_t n = at - SL_HDR < sizeof b ? at - SL_HDR : sizeof b;
        at -= n;
        if (s->rd(s->ctx, sec * SL_SECT + at, b, n)) return SL_SECT;
        for (uint32_t i = n; i > 0; i--) if (b[i - 1] != 0xFF) return at + i;
    }
    return SL_HDR;
}

/* finds the newest sector; false if the flash cannot be read */
static inline bool sl_open(sl_t *s) {
    s->have = false; s->ahead = 0;
    uint32_t best = 0, bseq = 0;
    for (uint32_t i = 0; i < s->nsect; i++) {
        uint32_t q;
        if (sl__hdr(s, i, &q) && (!s->have || (int32_t)(q - bseq) > 0)) { s->have = true; best = i; bseq = q; }
    }
    if (s->have) { s->cur = best; s->seq = bseq; s->off = sl__end(s, best); }
    return true;
}

/* the kept text, oldest first, in pieces to out(); returns the bytes given */
static inline uint32_t sl_load(sl_t *s, void (*out)(void *octx, const char *p, uint32_t n), void *octx) {
    if (!s->have) return 0;
    uint32_t total = 0;
    char b[512];
    for (uint32_t k = s->nsect; k > 0; k--) {             /* oldest (seq - nsect + 1) to newest */
        uint32_t want = s->seq - (k - 1), q;
        for (uint32_t i = 0; i < s->nsect; i++) {
            if (!sl__hdr(s, i, &q) || q != want) continue;
            uint32_t end = i == s->cur ? s->off : sl__end(s, i);
            for (uint32_t at = SL_HDR; at < end; ) {
                uint32_t n = end - at < sizeof b ? end - at : sizeof b;
                if (s->rd(s->ctx, i * SL_SECT + at, b, n)) return total;
                out(octx, b, n); total += n; at += n;
            }
            break;
        }
    }
    return total;
}

/* starts sector sec with seq (erasing it unless it is known to be erased) */
static inline bool sl__start(sl_t *s, uint32_t sec, uint32_t seq, bool erased) {
    if (!erased && s->er(s->ctx, sec * SL_SECT)) return false;
    uint32_t h[4] = { SL_MAGIC, seq, ~seq, 0 };
    if (s->wr(s->ctx, sec * SL_SECT, h, sizeof h)) return false;
    s->cur = sec; s->seq = seq; s->off = SL_HDR; s->have = true; if (s->ahead) s->ahead--;
    return true;
}

/* erases one sector ahead of time (when erasing is cheap: no Dreamcast session) until `want` after the
   current one are ready: during a session the log then has room without erasing. It costs the oldest text.
   True if it erased one. */
static inline bool sl_prepare(sl_t *s, uint32_t want) {
    if (want > s->nsect - 1) want = s->nsect - 1;
    if (!s->have || s->ahead >= want) return false;
    if (s->er(s->ctx, ((s->cur + 1 + s->ahead) % s->nsect) * SL_SECT)) return false;
    s->ahead++;
    return true;
}

/* forgets everything kept without erasing (a session is going on): the next text starts a sector whose
   seq is so far on that no older one counts any more. Until that text is written the old one still does. */
static inline void sl_forget(sl_t *s) {
    if (!s->have) return;
    s->seq += s->nsect; s->off = SL_SECT;
}

/* appends text; may_erase false: only into erased space. Returns the bytes taken (the rest waits). */
static inline uint32_t sl_append(sl_t *s, const char *p, uint32_t n, bool may_erase) {
    uint32_t done = 0;
    char b[256];
    while (done < n) {
        if (!s->have || s->off >= SL_SECT) {
            uint32_t sec = s->have ? (s->cur + 1) % s->nsect : 0;
            bool erased = s->ahead > 0;                     /* the next one, or sector 0 after a clear */
            if (!erased && !may_erase) break;
            if (!sl__start(s, sec, s->have ? s->seq + 1 : 1, erased)) break;
        }
        uint32_t k = n - done, room = SL_SECT - s->off;
        if (k > room) k = room;
        if (k > sizeof b) k = sizeof b;
        for (uint32_t i = 0; i < k; i++) { char c = p[done + i]; b[i] = (uint8_t)c == 0xFF ? '?' : c; }
        if (s->wr(s->ctx, s->cur * SL_SECT + s->off, b, k)) break;
        s->off += k; done += k;
    }
    return done;
}

/* forgets everything kept: erases every sector */
static inline bool sl_clear(sl_t *s) {
    bool ok = true;
    for (uint32_t i = 0; i < s->nsect; i++) if (s->er(s->ctx, i * SL_SECT)) ok = false;
    s->have = false; s->ahead = ok ? s->nsect : 0;        /* sector 0 and the rest are ready */
    return ok;
}
