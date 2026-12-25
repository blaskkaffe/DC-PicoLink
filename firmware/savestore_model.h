/* Save store: VMU saves kept in a flash area, compressed and deduplicated (host-compilable).
 *
 * The ESP32 keeps the saves of the recently played games here, also without Wi-Fi; the cloud
 * (cloudsave.c: WebDAV, Google Drive) gets readable files and is filled from here in the
 * background. Nothing here waits for the Dreamcast.
 *
 * A save is one VMU file (its 512-byte blocks) under a key (the caller's name for it, e.g. the
 * VMU file name), with a small "meta" blob (the VMU directory entry) and a version number that
 * grows per key. The newest SS_KEEP versions of each key are kept (ss_t.keep).
 *
 * Storage:
 *  - blocks: every distinct 512-byte block once, found by its FNV-1a 64 hash (checked byte by
 *    byte before it is shared), compressed with a small LZSS (ss_lz_pack): an empty block is a
 *    few bytes, a new version of a save costs only the blocks that changed.
 *  - a circular log of 4 KB sectors: records are appended at the head; when only the reserve
 *    is left, the oldest sector (the tail) is compacted: its records that are still needed are
 *    written again at the head, and it is erased. Every sector is erased in turn (even wear).
 *  - records: block, save (version + the list of its block hashes), drop (a key deleted up to a
 *    version). A record never spans sectors; each has a CRC: a record cut by a power loss ends
 *    the scan of its sector, the next write starts a new sector.
 *  - at start (ss_mount) the sectors are read in order and the index (blocks, saves) is built
 *    in RAM; a save whose blocks are not all there is dropped (its blocks went with an evicted
 *    version before the save record's sector was erased).
 *  - full: the oldest versions go first (by time), the newest version of a key last.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>

#define SS_SECTOR     4096u
#define SS_BLK        512u
#define SS_KEY        24                 /* key text, NUL-padded */
#define SS_META_MAX   64u
#define SS_MAX_BLOCKS 256u               /* a whole VMU (200 user blocks + system) */
#define SS_KEEP       5                  /* versions kept per key by default */
#define SS_RESERVE    4u                 /* free sectors kept for compaction: one sector's records may need two (ends of sectors), two more for a power cut in the middle */
#define SS_MAGIC      0x31535356u        /* "VSS1" */
#define SS_SHDR       16u                /* sector header */
#define SS_RHDR       8u                 /* record header */

#ifndef SS_REALLOC                      /* the ESP32 puts the index in PSRAM */
#define SS_REALLOC realloc
#define SS_FREE free
#endif

enum { SS_REC_BLOCK = 1, SS_REC_SAVE = 2, SS_REC_DROP = 3 };
enum { SS_OK = 0, SS_ERR_IO = -1, SS_ERR_FULL = -2, SS_ERR_ARG = -3, SS_ERR_MEM = -4, SS_ERR_NONE = -5 };

typedef struct {
    void *ctx;
    bool (*read)(void *ctx, uint32_t off, void *buf, size_t n);
    bool (*prog)(void *ctx, uint32_t off, const void *buf, size_t n);   /* only into erased bytes */
    bool (*erase)(void *ctx, uint32_t off);                             /* one SS_SECTOR */
    uint32_t size;                                                      /* bytes, a multiple of SS_SECTOR */
    /* called in the middle of a put or delete, after each erase and between long scans (NULL: not). Everything
       stored is readable at that moment (ss_newest, ss_hashes, ss_block, ss_get); nothing may be changed. A save
       takes up to 2 s of erasing, and the Dreamcast's reads of the virtual SD card must not wait for it. */
    void (*idle)(void *ctx);
} ss_flash_t;

typedef struct { uint64_t h; uint32_t off; uint16_t clen; uint16_t refs; } ss_blk_t;
typedef struct {
    char key[SS_KEY];
    uint32_t ver, time, size, off;       /* off: the save record */
    uint16_t nblk, flags;
    uint8_t live;
} ss_save_t;
typedef struct { char key[SS_KEY]; uint32_t upto, off; } ss_drop_t;

typedef struct {
    ss_flash_t f;
    uint32_t nsec, head, tail, wofs;     /* head: sector being written, wofs: its next free byte */
    uint32_t seq;                        /* the head sector's sequence number */
    ss_blk_t *blk; uint32_t nb, cb;
    ss_save_t *sv; uint32_t ns, cs;
    ss_drop_t *dr; uint32_t nd, cd;
    int keep;
    uint32_t erases, compactions, evicted, bad_records;
    uint8_t compacting, noidle;
    uint8_t buf[SS_SECTOR];              /* scratch: one sector */
    uint8_t sb[SS_SECTOR];               /* the sector being compacted */
    uint8_t blkbuf[SS_BLK];
    uint8_t rec[SS_RHDR + SS_KEY + 18 + SS_META_MAX + 8 * SS_MAX_BLOCKS];   /* a save record being built */
    uint64_t hh[SS_MAX_BLOCKS];          /* a save's block hashes (ss_get) */
    /* all buffers are here, none static or on the stack (the ESP32 keeps ss_t in PSRAM) */
} ss_t;

/* ---------- small helpers ---------- */
static inline uint32_t ss_crc32(const void *d, size_t n) {
    const uint8_t *p = d; uint32_t c = 0xFFFFFFFFu;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); }
    return ~c;
}
static inline uint64_t ss_hash(const uint8_t *d, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= d[i]; h *= 1099511628211ull; }
    return h;
}
static inline void ss__w16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void ss__w32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static inline void ss__w64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static inline uint16_t ss__r16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t ss__r32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline uint64_t ss__r64(const uint8_t *p) { uint64_t v = 0; for (int i = 7; i >= 0; i--) v = v << 8 | p[i]; return v; }

/* ---------- LZSS for one block ----------
   A flag byte for every 8 items (bit set = a match). Literal: one byte. Match: two bytes
   (offset-1: 12 bits, length-3: 4 bits; 15 = one more byte added: lengths 3..273).
   Returns the packed length, or 0 if it does not get smaller than n (stored as it is). */
static inline size_t ss_lz_pack(const uint8_t *in, size_t n, uint8_t *out, size_t cap) {
    size_t o = 0, i = 0;
    while (i < n) {
        if (o >= cap) return 0;
        size_t fpos = o++; uint8_t flags = 0;
        for (int b = 0; b < 8 && i < n; b++) {
            size_t best = 0, boff = 0;
            size_t maxl = n - i < 273 ? n - i : 273;
            size_t lo = i > 4096 ? i - 4096 : 0;
            for (size_t j = lo; j < i; j++) {
                size_t l = 0;
                while (l < maxl && in[j + l] == in[i + l]) l++;
                if (l > best) { best = l; boff = i - j; if (l == maxl) break; }
            }
            if (best >= 3) {
                size_t need = best - 3 >= 15 ? 3 : 2;
                if (o + need > cap) return 0;
                uint16_t lv = (uint16_t)(best - 3 >= 15 ? 15 : best - 3);
                uint16_t t = (uint16_t)((boff - 1) << 4 | lv);
                out[o++] = (uint8_t)t; out[o++] = (uint8_t)(t >> 8);
                if (lv == 15) out[o++] = (uint8_t)(best - 18);
                flags |= (uint8_t)(1u << b);
                i += best;
            } else {
                if (o + 1 > cap) return 0;
                out[o++] = in[i++];
            }
        }
        out[fpos] = flags;
    }
    return o < n ? o : 0;
}
/* false = damaged */
static inline bool ss_lz_unpack(const uint8_t *in, size_t n, uint8_t *out, size_t want) {
    size_t i = 0, o = 0;
    while (o < want) {
        if (i >= n) return false;
        uint8_t flags = in[i++];
        for (int b = 0; b < 8 && o < want; b++) {
            if (flags & (1u << b)) {
                if (i + 2 > n) return false;
                uint16_t t = (uint16_t)(in[i] | in[i + 1] << 8); i += 2;
                size_t off = (size_t)(t >> 4) + 1, len = (size_t)(t & 15) + 3;
                if ((t & 15) == 15) { if (i >= n) return false; len += in[i++]; }
                if (off > o || o + len > want) return false;
                for (size_t k = 0; k < len; k++, o++) out[o] = out[o - off];
            } else {
                if (i >= n) return false;
                out[o++] = in[i++];
            }
        }
    }
    return true;
}

/* ---------- records ----------
   sector: [magic 4][seq 4][crc of the 8 bytes 4][pad 4] then records, each 4-byte aligned:
   [type 1][0 1][len 2][crc 4][payload len]. Erased: type 0xFF. */
static inline void ss__idle(ss_t *s) { if (s->f.idle && !s->noidle) s->f.idle(s->f.ctx); }
static inline uint32_t ss__align(uint32_t v) { return (v + 3u) & ~3u; }
static inline uint32_t ss__sec_off(const ss_t *s, uint32_t sec) { (void)s; return sec * SS_SECTOR; }

static inline bool ss__grow(void **p, uint32_t *cap, uint32_t need, size_t el) {
    if (need <= *cap) return true;
    uint32_t nc = *cap ? *cap * 2 : 64; while (nc < need) nc *= 2;
    void *q = SS_REALLOC(*p, (size_t)nc * el);
    if (!q) return false;
    *p = q; *cap = nc; return true;
}

/* s->blk is kept sorted by hash */
static inline uint32_t ss__blk_pos(const ss_t *s, uint64_t h) {
    uint32_t lo = 0, hi = s->nb;
    while (lo < hi) { uint32_t m = (lo + hi) / 2; if (s->blk[m].h < h) lo = m + 1; else hi = m; }
    return lo;
}
static inline ss_blk_t *ss__find_blk(ss_t *s, uint64_t h) {
    uint32_t i = ss__blk_pos(s, h);
    return i < s->nb && s->blk[i].h == h ? &s->blk[i] : NULL;
}
static inline ss_blk_t *ss__add_blk(ss_t *s, uint64_t h, uint32_t off, uint16_t clen, uint16_t refs) {
    if (!ss__grow((void **)&s->blk, &s->cb, s->nb + 1, sizeof *s->blk)) return NULL;
    uint32_t i = ss__blk_pos(s, h);
    memmove(&s->blk[i + 1], &s->blk[i], (s->nb - i) * sizeof *s->blk);
    s->blk[i] = (ss_blk_t){ h, off, clen, refs };
    s->nb++;
    return &s->blk[i];
}
static inline ss_blk_t *ss__find_blk_at(ss_t *s, uint32_t off) {
    for (uint32_t i = 0; i < s->nb; i++) if (s->blk[i].off == off) return &s->blk[i];
    return NULL;
}

/* a block's 512 bytes from flash; false = unreadable */
static inline bool ss__load_blk(ss_t *s, const ss_blk_t *b, uint8_t *out) {
    uint8_t tmp[SS_RHDR + 12 + SS_BLK];
    uint32_t len = SS_RHDR + 12u + b->clen;
    if (len > sizeof tmp || !s->f.read(s->f.ctx, b->off, tmp, len)) return false;
    const uint8_t *p = tmp + SS_RHDR;
    if (ss__r32(tmp + 4) != ss_crc32(p, ss__r16(tmp + 2))) return false;
    uint8_t method = p[8];
    if (method == 0) { if (b->clen != SS_BLK) return false; memcpy(out, p + 12, SS_BLK); return true; }
    return ss_lz_unpack(p + 12, b->clen, out, SS_BLK);
}

static inline bool ss__new_sector(ss_t *s);
static inline int  ss__compact(ss_t *s);

static inline uint32_t ss__free_sectors(const ss_t *s) {
    /* sectors after the head up to the tail (the head itself is in use) */
    return (s->tail + s->nsec - s->head - 1) % s->nsec;
}

/* append one record; returns its flash offset or 0 on failure (offset 0 is a sector header) */
static inline uint32_t ss__append(ss_t *s, uint8_t type, const uint8_t *pay, uint16_t len) {
    uint32_t need = ss__align(SS_RHDR + len);
    if (need > SS_SECTOR - SS_SHDR) return 0;
    if (s->wofs + need > SS_SECTOR) {
        /* keep the reserve for compaction: compact the tail first (it may use the reserve) */
        for (uint32_t g = 0; !s->compacting && ss__free_sectors(s) < SS_RESERVE; g++)
            if (g > s->nsec || ss__compact(s) != SS_OK) return 0;
        if (ss__free_sectors(s) == 0) return 0;
        if (!ss__new_sector(s)) return 0;
    }
    uint8_t h[SS_RHDR];
    h[0] = type; h[1] = 0; ss__w16(h + 2, len); ss__w32(h + 4, ss_crc32(pay, len));
    uint32_t at = ss__sec_off(s, s->head) + s->wofs;
    /* payload first, header last: a cut write leaves an erased type byte (0xFF): end of the sector */
    if (len && !s->f.prog(s->f.ctx, at + SS_RHDR, pay, len)) return 0;
    if (!s->f.prog(s->f.ctx, at, h, SS_RHDR)) return 0;
    s->wofs += need;
    return at;
}

static inline bool ss__write_sec_hdr(ss_t *s, uint32_t sec, uint32_t seq) {
    uint8_t h[SS_SHDR];
    memset(h, 0xFF, sizeof h);
    ss__w32(h, SS_MAGIC); ss__w32(h + 4, seq); ss__w32(h + 8, ss_crc32(h, 8));
    return s->f.prog(s->f.ctx, ss__sec_off(s, sec), h, 12);
}

static inline bool ss__new_sector(ss_t *s) {
    uint32_t n = (s->head + 1) % s->nsec;
    if (n == s->tail) return false;
    if (!s->f.erase(s->f.ctx, ss__sec_off(s, n))) return false;    /* erased already, but a cut write may have left bytes */
    s->erases++;
    if (!ss__write_sec_hdr(s, n, s->seq + 1)) return false;
    s->seq++; s->head = n; s->wofs = SS_SHDR;
    ss__idle(s);
    return true;
}

/* ---------- the index ---------- */
static inline int ss__save_cmp_newest(const ss_save_t *a, const ss_save_t *b) { return a->ver > b->ver; }

/* mark the live versions: the newest s->keep per key, above its drops, with all blocks present */
static inline void ss__relive(ss_t *s) {
    for (uint32_t i = 0; i < s->nb; i++) s->blk[i].refs = 0;
    for (uint32_t i = 0; i < s->ns; i++) {
        ss_save_t *v = &s->sv[i];
        if (v->live == 2) continue;              /* gone: evicted, or a block missing */
        v->live = 1;
        for (uint32_t d = 0; d < s->nd; d++) if (!strncmp(s->dr[d].key, v->key, SS_KEY) && v->ver <= s->dr[d].upto) v->live = 0;
        if (!v->live) continue;
        int newer = 0;
        for (uint32_t j = 0; j < s->ns; j++)
            if (j != i && s->sv[j].live != 2 && !strncmp(s->sv[j].key, v->key, SS_KEY) && s->sv[j].ver > v->ver) newer++;
        if (newer >= s->keep) v->live = 0;
    }
}

/* the block hashes of a save record (read from flash into s->buf); NULL on error */
static inline const uint8_t *ss__save_hashes(ss_t *s, const ss_save_t *v, const uint8_t **meta, uint16_t *mlen) {
    if (!s->f.read(s->f.ctx, v->off, s->buf, SS_RHDR)) return NULL;
    uint16_t len = ss__r16(s->buf + 2);
    if (len > SS_SECTOR - SS_SHDR - SS_RHDR || !s->f.read(s->f.ctx, v->off + SS_RHDR, s->buf + SS_RHDR, len)) return NULL;
    if (ss__r32(s->buf + 4) != ss_crc32(s->buf + SS_RHDR, len)) return NULL;
    const uint8_t *p = s->buf + SS_RHDR;
    uint16_t ml = ss__r16(p + SS_KEY + 16);
    if (meta) *meta = p + SS_KEY + 18;
    if (mlen) *mlen = ml;
    return p + SS_KEY + 18 + ml;
}

/* count references of live saves; a live save with a missing block is dropped */
static inline void ss__refs(ss_t *s) {
    for (int pass = 0; pass < 2; pass++) {       /* again when a save was found broken: an older one may be kept instead */
        bool broken = false;
        ss__relive(s);
        for (uint32_t i = 0; i < s->ns; i++) {
            ss_save_t *v = &s->sv[i];
            if (v->live != 1) continue;
            const uint8_t *hs = ss__save_hashes(s, v, NULL, NULL);
            bool ok = hs != NULL;
            for (uint32_t k = 0; ok && k < v->nblk; k++) if (!ss__find_blk(s, ss__r64(hs + 8 * k))) ok = false;
            if (!ok) { v->live = 2; broken = true; continue; }
            for (uint32_t k = 0; k < v->nblk; k++) ss__find_blk(s, ss__r64(hs + 8 * k))->refs++;
            if (i % 8 == 7) ss__idle(s);         /* hs (s->buf) is done with: a reader may use it */
        }
        if (!broken) return;
    }
}

/* forget dead saves and unreferenced blocks in RAM (their records go when their sector is compacted) */
static inline void ss__prune(ss_t *s) {
    uint32_t w = 0;
    for (uint32_t i = 0; i < s->ns; i++) if (s->sv[i].live == 1) s->sv[w++] = s->sv[i];
    s->ns = w; w = 0;
    for (uint32_t i = 0; i < s->nb; i++) if (s->blk[i].refs) s->blk[w++] = s->blk[i];
    s->nb = w;
}

static inline bool ss__scan_record(ss_t *s, uint8_t type, const uint8_t *p, uint16_t len, uint32_t at) {
    if (type == SS_REC_BLOCK && len >= 12) {
        uint64_t h = ss__r64(p);
        ss_blk_t *b = ss__find_blk(s, h);
        if (b) { b->off = at; return true; }     /* a copy made by compaction before its sector was erased: the copy counts */
        if (!ss__add_blk(s, h, at, (uint16_t)(len - 12), 0)) return false;
    } else if (type == SS_REC_SAVE && len >= SS_KEY + 18) {
        ss_save_t v; memset(&v, 0, sizeof v);
        memcpy(v.key, p, SS_KEY);
        v.ver = ss__r32(p + SS_KEY); v.time = ss__r32(p + SS_KEY + 4); v.size = ss__r32(p + SS_KEY + 8);
        v.nblk = ss__r16(p + SS_KEY + 12); v.flags = ss__r16(p + SS_KEY + 14); v.off = at;
        for (uint32_t i = 0; i < s->ns; i++)
            if (!strncmp(s->sv[i].key, v.key, SS_KEY) && s->sv[i].ver == v.ver) { s->sv[i].off = at; return true; }   /* a compaction copy */
        if (!ss__grow((void **)&s->sv, &s->cs, s->ns + 1, sizeof *s->sv)) return false;
        s->sv[s->ns++] = v;
    } else if (type == SS_REC_DROP && len >= SS_KEY + 4) {
        uint32_t upto = ss__r32(p + SS_KEY);
        for (uint32_t i = 0; i < s->nd; i++)
            if (!strncmp(s->dr[i].key, (const char *)p, SS_KEY)) { if (upto > s->dr[i].upto) s->dr[i].upto = upto; s->dr[i].off = at; return true; }
        if (!ss__grow((void **)&s->dr, &s->cd, s->nd + 1, sizeof *s->dr)) return false;
        memcpy(s->dr[s->nd].key, p, SS_KEY); s->dr[s->nd].upto = upto; s->dr[s->nd].off = at; s->nd++;
    }
    return true;
}

static inline void ss_free(ss_t *s) {
    SS_FREE(s->blk); SS_FREE(s->sv); SS_FREE(s->dr);
    s->blk = NULL; s->sv = NULL; s->dr = NULL; s->nb = s->ns = s->nd = s->cb = s->cs = s->cd = 0;
}

/* an empty store */
static inline int ss_format(ss_t *s) {
    for (uint32_t i = 0; i < s->nsec; i++) { if (!s->f.erase(s->f.ctx, ss__sec_off(s, i))) return SS_ERR_IO; s->erases++; }
    s->nb = s->ns = s->nd = 0;
    s->head = s->tail = 0; s->seq = 1; s->wofs = SS_SHDR;
    return ss__write_sec_hdr(s, 0, 1) ? SS_OK : SS_ERR_IO;
}

/* read the area; an area without a store gets an empty one */
static inline int ss_mount(ss_t *s, const ss_flash_t *f) {
    ss_free(s);
    int keep = s->keep;
    memset(s, 0, sizeof *s);
    s->keep = keep > 0 ? keep : SS_KEEP;
    s->f = *f;
    s->nsec = f->size / SS_SECTOR;
    if (s->nsec < SS_RESERVE + 2) return SS_ERR_ARG;
    /* the sectors with a header, by sequence */
    uint32_t best_lo = 0, best_hi = 0, lo_seq = 0xFFFFFFFFu, hi_seq = 0; bool any = false;
    for (uint32_t i = 0; i < s->nsec; i++) {
        uint8_t h[12];
        if (!f->read(f->ctx, ss__sec_off(s, i), h, 12)) return SS_ERR_IO;
        if (ss__r32(h) != SS_MAGIC || ss__r32(h + 8) != ss_crc32(h, 8)) continue;
        uint32_t q = ss__r32(h + 4); any = true;
        if (q < lo_seq) { lo_seq = q; best_lo = i; }
        if (q >= hi_seq) { hi_seq = q; best_hi = i; }
    }
    if (!any) return ss_format(s);
    s->tail = best_lo; s->head = best_hi; s->seq = hi_seq;
    /* the sectors from tail to head, in order (a valid store is one unbroken run) */
    for (uint32_t k = 0, sec = s->tail; ; k++, sec = (sec + 1) % s->nsec) {
        uint32_t base = ss__sec_off(s, sec);
        if (!f->read(f->ctx, base, s->buf, SS_SECTOR)) return SS_ERR_IO;
        uint32_t o = SS_SHDR, end = SS_SECTOR; bool cut = false;
        if (ss__r32(s->buf) == SS_MAGIC) {
            while (o + SS_RHDR <= SS_SECTOR) {
                uint8_t type = s->buf[o];
                if (type == 0xFF) break;
                uint16_t len = ss__r16(s->buf + o + 2);
                if (o + SS_RHDR + len > SS_SECTOR || ss__r32(s->buf + o + 4) != ss_crc32(s->buf + o + SS_RHDR, len)) { s->bad_records++; cut = true; break; }
                if (!ss__scan_record(s, type, s->buf + o + SS_RHDR, len, base + o)) return SS_ERR_MEM;
                o += ss__align(SS_RHDR + len);
            }
            end = o;
            /* after the last record the head must be erased: a write cut before its header leaves
               programmed bytes there (payload first, header last), and writing over them breaks the next record */
            if (sec == s->head) for (uint32_t i = end; i < SS_SECTOR && !cut; i++) if (s->buf[i] != 0xFF) cut = true;
        }
        if (sec == s->head) { s->wofs = cut ? SS_SECTOR : end; break; }    /* a damaged head: the next write starts a new sector */
        if (k > s->nsec) return SS_ERR_IO;
    }
    ss__refs(s);
    ss__prune(s);
    return SS_OK;
}

/* the newest version number of a key (0: none) */
static inline uint32_t ss_newest(const ss_t *s, const char *key, uint32_t *idx) {
    uint32_t best = 0;
    for (uint32_t i = 0; i < s->ns; i++)
        if (!strncmp(s->sv[i].key, key, SS_KEY) && s->sv[i].ver > best) { best = s->sv[i].ver; if (idx) *idx = i; }
    return best;
}

/* bytes still needed in flash: live records (sizes are estimates for blocks: their packed length) */
static inline uint32_t ss_live_bytes(ss_t *s) {
    uint32_t t = 0;
    for (uint32_t i = 0; i < s->nb; i++) t += ss__align(SS_RHDR + 12u + s->blk[i].clen);
    for (uint32_t i = 0; i < s->ns; i++) t += ss__align(SS_RHDR + SS_KEY + 18u + SS_META_MAX + 8u * s->sv[i].nblk);
    for (uint32_t i = 0; i < s->nd; i++) t += ss__align(SS_RHDR + SS_KEY + 4u);
    return t;
}
/* what the live records may take: 3/4 of the sectors outside the reserve. The log is compacted
   oldest sector first, so every sector must hold some dead space on average, more than the end
   of a sector a record did not fit in (up to a block record, ~530 bytes); with 7/8 the free
   sectors ran out after power cuts in the test. */
static inline uint32_t ss_capacity(const ss_t *s) { return (s->nsec - SS_RESERVE - 1) * ((SS_SECTOR - SS_SHDR) / 4 * 3); }

/* compact the tail sector: rewrite what is still needed at the head, erase it */
/* No free sector at all (power cuts in the middle of compactions, each leaving the rest of a head
   sector unusable): the tail is erased and its records written back into it as the new head.
   A cut between the erase and the rewrite loses what the tail held: the last resort only. */
static inline int ss__compact(ss_t *s) {
    if (s->tail == s->head) return SS_ERR_FULL;
    uint32_t sec = s->tail, base = ss__sec_off(s, sec);
    uint8_t *sb = s->sb;                          /* the tail sector (s->buf is used by appends) */
    if (!s->f.read(s->f.ctx, base, sb, SS_SECTOR)) return SS_ERR_IO;
    bool inplace = ss__free_sectors(s) == 0;
    if (inplace) {                                /* what it held is only in RAM until it is written back: no reads meanwhile */
        s->noidle = 1;
        if (!s->f.erase(s->f.ctx, base)) { s->noidle = 0; return SS_ERR_IO; }
        s->erases++;
        if (!ss__write_sec_hdr(s, sec, s->seq + 1)) { s->noidle = 0; return SS_ERR_IO; }
        s->seq++; s->head = sec; s->wofs = SS_SHDR;
        s->tail = (s->tail + 1) % s->nsec;
    }
    s->compacting = 1;
    uint32_t o = SS_SHDR, moved = 0;
    while (ss__r32(sb) == SS_MAGIC && o + SS_RHDR <= SS_SECTOR) {
        uint8_t type = sb[o];
        if (type == 0xFF) break;
        uint16_t len = ss__r16(sb + o + 2);
        if (o + SS_RHDR + len > SS_SECTOR || ss__r32(sb + o + 4) != ss_crc32(sb + o + SS_RHDR, len)) break;
        uint32_t at = base + o;
        bool need = false;
        if (type == SS_REC_BLOCK) { ss_blk_t *b = ss__find_blk_at(s, at); need = b && b->refs; }
        else if (type == SS_REC_SAVE) { for (uint32_t i = 0; i < s->ns; i++) if (s->sv[i].off == at && s->sv[i].live == 1) need = true; }
        else if (type == SS_REC_DROP) { for (uint32_t i = 0; i < s->nd; i++) if (s->dr[i].off == at) need = true; }
        if (need) {
            uint32_t nat = ss__append(s, type, sb + o + SS_RHDR, len);
            if (!nat) { s->compacting = 0; s->noidle = 0; return SS_ERR_FULL; }
            if (type == SS_REC_BLOCK) ss__find_blk_at(s, at)->off = nat;
            else if (type == SS_REC_SAVE) { for (uint32_t i = 0; i < s->ns; i++) if (s->sv[i].off == at) s->sv[i].off = nat; }
            else { for (uint32_t i = 0; i < s->nd; i++) if (s->dr[i].off == at) s->dr[i].off = nat; }
            if (++moved % 8 == 0) ss__idle(s);
        }
        o += ss__align(SS_RHDR + len);
    }
    s->compacting = 0; s->noidle = 0;
    s->compactions++;
    if (inplace) return SS_OK;
    if (!s->f.erase(s->f.ctx, base)) return SS_ERR_IO;
    s->erases++;
    s->tail = (s->tail + 1) % s->nsec;
    ss__idle(s);
    return SS_OK;
}

static inline uint32_t ss__append(ss_t *s, uint8_t type, const uint8_t *pay, uint16_t len);
static inline bool ss__scan_record(ss_t *s, uint8_t type, const uint8_t *p, uint16_t len, uint32_t at);
/* a drop record: the key's versions up to `upto` are gone (also after a restart) */
static inline bool ss__drop(ss_t *s, const char *key, uint32_t upto) {
    uint8_t p[SS_KEY + 4];
    memset(p, 0, SS_KEY);
    for (int i = 0; i < SS_KEY - 1 && key[i]; i++) p[i] = (uint8_t)key[i];
    ss__w32(p + SS_KEY, upto);
    uint32_t at = ss__append(s, SS_REC_DROP, p, sizeof p);
    return at && ss__scan_record(s, SS_REC_DROP, p, sizeof p, at);
}

/* what goes when the store is full: more games before more versions of one game. First an older
   version of the game that keeps the most versions (the oldest of them); only when every game is
   down to its newest version, the game played longest ago. A key's versions go oldest first, so a
   drop record up to it says exactly this. */
static inline uint32_t ss__versions(const ss_t *s, const char *key) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < s->ns; i++) if (s->sv[i].live == 1 && !strncmp(s->sv[i].key, key, SS_KEY)) n++;
    return n;
}
static inline bool ss__evict_one(ss_t *s) {
    int pick = -1; uint32_t pick_n = 0;
    for (uint32_t i = 0; i < s->ns; i++) {
        ss_save_t *v = &s->sv[i];
        if (v->live != 1) continue;
        uint32_t n = ss__versions(s, v->key);
        bool newest = ss_newest(s, v->key, NULL) == v->ver;
        if (n > 1 && newest) continue;                       /* never a newest while older versions of it are there */
        if (pick < 0 || n > pick_n || (n == pick_n && v->time < s->sv[pick].time)) { pick = (int)i; pick_n = n; }
    }
    if (pick < 0) return false;
    char key[SS_KEY]; memcpy(key, s->sv[pick].key, SS_KEY);
    uint32_t upto = s->sv[pick].ver;
    s->sv[pick].live = 2;
    s->evicted++;
    return ss__drop(s, key, upto);
}

/* make room for `need` more bytes of records; the space of evicted versions comes back when their sectors are compacted */
static inline int ss__room(ss_t *s, uint32_t need) {
    while (ss_live_bytes(s) + need > ss_capacity(s)) {
        if (!ss__evict_one(s)) return SS_ERR_FULL;
        ss__refs(s); ss__prune(s);
    }
    uint32_t guard = 0;
    while (ss__free_sectors(s) < SS_RESERVE) {
        int r = ss__compact(s);
        if (r) return r;
        if (++guard > s->nsec * 2) return SS_ERR_FULL;
    }
    return SS_OK;
}

/* store a save. meta: up to SS_META_MAX bytes kept with it. Returns SS_OK and its version. */
static inline int ss_put(ss_t *s, const char *key, const void *meta, uint16_t mlen, const uint8_t *data, uint32_t size,
                         uint32_t time, uint32_t *ver_out) {
    if (!key || !key[0] || strlen(key) >= SS_KEY || mlen > SS_META_MAX || size == 0 || size > SS_MAX_BLOCKS * SS_BLK) return SS_ERR_ARG;
    uint16_t nblk = (uint16_t)((size + SS_BLK - 1) / SS_BLK);
    uint32_t newest = ss_newest(s, key, NULL), ver = newest + 1;
    for (uint32_t d = 0; d < s->nd; d++) if (!strncmp(s->dr[d].key, key, SS_KEY) && s->dr[d].upto >= ver) ver = s->dr[d].upto + 1;
    /* the worst case: every block new and stored as it is */
    uint32_t need = nblk * ss__align(SS_RHDR + 12u + SS_BLK) + ss__align(SS_RHDR + SS_KEY + 18u + mlen + 8u * nblk);
    int r = ss__room(s, need);
    if (r) return r;
    uint8_t *rec = s->rec;
    uint8_t *hs = rec + SS_KEY + 18 + mlen;
    for (uint32_t k = 0; k < nblk; k++) {
        uint8_t blk[SS_BLK];
        uint32_t n = size - k * SS_BLK; if (n > SS_BLK) n = SS_BLK;
        memset(blk, 0, SS_BLK); memcpy(blk, data + k * SS_BLK, n);
        uint64_t h = ss_hash(blk, SS_BLK);
        ss_blk_t *b = ss__find_blk(s, h);
        if (b) {
            if (!ss__load_blk(s, b, s->blkbuf) || memcmp(s->blkbuf, blk, SS_BLK)) {
                /* a hash collision (or damage): store it under a changed hash */
                h ^= 0x9E3779B97F4A7C15ull * (k + 1); b = ss__find_blk(s, h);
                if (b && (!ss__load_blk(s, b, s->blkbuf) || memcmp(s->blkbuf, blk, SS_BLK))) return SS_ERR_IO;
            }
        }
        if (!b) {
            uint8_t pay[12 + SS_BLK];
            ss__w64(pay, h);
            size_t c = ss_lz_pack(blk, SS_BLK, pay + 12, SS_BLK - 1);
            pay[8] = c ? 1 : 0; pay[9] = pay[10] = pay[11] = 0;
            if (!c) { memcpy(pay + 12, blk, SS_BLK); c = SS_BLK; }
            uint32_t at = ss__append(s, SS_REC_BLOCK, pay, (uint16_t)(12 + c));
            if (!at) return SS_ERR_IO;
            if (!ss__add_blk(s, h, at, (uint16_t)c, 1)) return SS_ERR_MEM;    /* refs 1: compaction keeps it until the save record is written */
        }
        ss__w64(hs + 8 * k, h);
        if (k % 8 == 7) ss__idle(s);
    }
    /* the same as the newest version (openMenu backs the VMU up after every game, saved in it or not): that one
       stands, or five games without a save would push every older version out */
    uint32_t ni;
    if (newest && ss_newest(s, key, &ni) == newest && s->sv[ni].live == 1 && s->sv[ni].size == size && s->sv[ni].nblk == nblk) {
        ss_save_t nv = s->sv[ni]; const uint8_t *m; uint16_t ml;
        const uint8_t *oh = ss__save_hashes(s, &nv, &m, &ml);
        if (oh && ml == mlen && (!ml || !memcmp(m, meta, ml)) && !memcmp(oh, hs, 8u * nblk)) { if (ver_out) *ver_out = newest; return SS_OK; }
    }
    uint8_t *p = rec;
    memset(p, 0, SS_KEY); memcpy(p, key, strlen(key));
    ss__w32(p + SS_KEY, ver); ss__w32(p + SS_KEY + 4, time); ss__w32(p + SS_KEY + 8, size);
    ss__w16(p + SS_KEY + 12, nblk); ss__w16(p + SS_KEY + 14, 0); ss__w16(p + SS_KEY + 16, mlen);
    if (mlen) memcpy(p + SS_KEY + 18, meta, mlen);
    uint16_t len = (uint16_t)(SS_KEY + 18 + mlen + 8u * nblk);
    uint32_t at = ss__append(s, SS_REC_SAVE, rec, len);
    if (!at) return SS_ERR_IO;
    if (!ss__grow((void **)&s->sv, &s->cs, s->ns + 1, sizeof *s->sv)) return SS_ERR_MEM;
    ss_save_t v; memset(&v, 0, sizeof v);
    memcpy(v.key, rec, SS_KEY); v.ver = ver; v.time = time; v.size = size; v.nblk = nblk; v.off = at; v.live = 1;
    s->sv[s->ns++] = v;
    ss__refs(s); ss__prune(s);
    if (ver_out) *ver_out = ver;
    return SS_OK;
}

/* a save back: version 0 = the newest. buf gets size bytes, meta up to SS_META_MAX. */
static inline int ss_get(ss_t *s, const char *key, uint32_t ver, uint8_t *buf, uint32_t cap, uint32_t *size,
                         uint8_t *meta, uint16_t *mlen, uint32_t *ver_out, uint32_t *time_out) {
    int idx = -1;
    for (uint32_t i = 0; i < s->ns; i++)
        if (!strncmp(s->sv[i].key, key, SS_KEY) && (ver ? s->sv[i].ver == ver : (idx < 0 || s->sv[i].ver > s->sv[idx].ver))) idx = (int)i;
    if (idx < 0) return SS_ERR_NONE;
    ss_save_t v = s->sv[idx];
    if (v.size > cap) return SS_ERR_ARG;
    const uint8_t *m; uint16_t ml;
    const uint8_t *hs = ss__save_hashes(s, &v, &m, &ml);
    if (!hs) return SS_ERR_IO;
    if (meta && mlen) { memcpy(meta, m, ml); *mlen = ml; }
    uint64_t *hh = s->hh;
    for (uint32_t k = 0; k < v.nblk; k++) hh[k] = ss__r64(hs + 8 * k);     /* s->buf is reused below */
    for (uint32_t k = 0; k < v.nblk; k++) {
        ss_blk_t *b = ss__find_blk(s, hh[k]);
        if (!b || !ss__load_blk(s, b, s->blkbuf)) return SS_ERR_IO;
        uint32_t n = v.size - k * SS_BLK; if (n > SS_BLK) n = SS_BLK;
        memcpy(buf + k * SS_BLK, s->blkbuf, n);
    }
    if (size) *size = v.size;
    if (ver_out) *ver_out = v.ver;
    if (time_out) *time_out = v.time;
    return SS_OK;
}

/* a save's newest version block by block (the virtual SD card): its block hashes first, then any block of them */
static inline int ss_hashes(ss_t *s, const char *key, uint64_t *hh, uint32_t *nblk) {
    uint32_t i;
    if (!ss_newest(s, key, &i)) return SS_ERR_NONE;
    ss_save_t v = s->sv[i];
    const uint8_t *m; uint16_t ml;
    const uint8_t *hs = ss__save_hashes(s, &v, &m, &ml);
    if (!hs) return SS_ERR_IO;
    for (uint32_t k = 0; k < v.nblk; k++) hh[k] = ss__r64(hs + 8 * k);
    *nblk = v.nblk;
    return SS_OK;
}
static inline bool ss_block(ss_t *s, uint64_t h, uint8_t *out) { ss_blk_t *b = ss__find_blk(s, h); return b && ss__load_blk(s, b, out); }

/* delete all versions of a key */
static inline int ss_delete(ss_t *s, const char *key) {
    uint32_t newest = ss_newest(s, key, NULL);
    if (!newest) return SS_ERR_NONE;
    int r = ss__room(s, ss__align(SS_RHDR + SS_KEY + 4));
    if (r) return r;
    if (!ss__drop(s, key, newest)) return SS_ERR_IO;
    ss__refs(s); ss__prune(s);
    return SS_OK;
}

typedef struct { uint32_t saves, keys, blocks, packed, raw, live, cap, erases; } ss_stats_t;
static inline void ss_stats(ss_t *s, ss_stats_t *t) {
    memset(t, 0, sizeof *t);
    t->saves = s->ns; t->blocks = s->nb; t->erases = s->erases;
    for (uint32_t i = 0; i < s->nb; i++) t->packed += s->blk[i].clen;
    for (uint32_t i = 0; i < s->ns; i++) {
        t->raw += s->sv[i].size;
        if (ss_newest(s, s->sv[i].key, NULL) == s->sv[i].ver) t->keys++;
    }
    t->live = ss_live_bytes(s); t->cap = ss_capacity(s);
}
