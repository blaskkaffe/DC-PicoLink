/* The virtual SD card (host-compilable): a FAT16 card made up from files kept elsewhere (the box's
 * save store), read and written block by block as the Dreamcast does through the cable.
 *
 * Why: a stack without an SD card must look to the Dreamcast exactly like one with a card (openMenu's
 * Serial VMU, docs/SAVES.md). The cable's SD emulation takes its blocks from a source (sd_model.h:
 * the slot card, the Pi's dcsd); the ESP32 is one more source, and this is what it answers.
 *
 * Reading: every block is made on the spot from the layout (MBR, boot sector, FAT, directories) or
 * from the provider (a file's bytes), unless the Dreamcast wrote that block: then its bytes (the
 * overlay). Writing: blocks go into the overlay. vc_commit() then reads the card as the Dreamcast
 * left it (directories and FAT chains, long names), hands every new or changed file the provider
 * accepts to it whole, says which ones were deleted, and takes that card as its layout: the overlay
 * keeps the FAT and directory blocks as the Dreamcast wrote them (its cached view stays right) and
 * drops the data blocks the provider now serves. vc_rebuild() lays everything out anew from the
 * provider's list (contiguous, the overlay gone): only when no program has the card mounted (the box
 * starts, the Dreamcast starts the card again with CMD0).
 *
 * What is shown and taken is the provider's choice (accept): openMenu's folder now, everything later
 * (docs/SAVES.md). The provider may store a file differently (a VMU image with its free blocks blank):
 * it is read back as the provider gives it after a commit.
 *
 * Geometry: an MBR with one FAT16 partition at block 2048, 64 MB, 4 KB clusters, 2 FATs of 64
 * blocks (the second is never kept: it reads as the first), 512 root entries. FAT16 has no FSInfo
 * block to keep in step, and KallistiOS and FatFs both mount it.
 *
 * The includer defines VC_ALLOC(n) (zeroed memory or NULL) and VC_FREE(p) before including.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <ctype.h>

#ifndef VC_ALLOC
#include <stdlib.h>
#define VC_ALLOC(n) calloc(1, (n))
#define VC_FREE(p) free(p)
#endif

#define VC_BS        512u
#define VC_PART      2048u
#define VC_PSECT     131072u                          /* 64 MB: 16000 clusters, the box keeps two bytes for each */
#define VC_BLOCKS    (VC_PART + VC_PSECT)
#define VC_RSVD      4u
#define VC_FATSZ     64u
#define VC_NFAT      2u
#define VC_ROOTENT   512u
#define VC_ROOTSZ    (VC_ROOTENT * 32u / VC_BS)
#define VC_SPC       8u
#define VC_CLUS      (VC_SPC * VC_BS)
#define VC_FAT1      (VC_PART + VC_RSVD)
#define VC_FAT2      (VC_FAT1 + VC_FATSZ)
#define VC_ROOT      (VC_FAT2 + VC_FATSZ)
#define VC_DATA      (VC_ROOT + VC_ROOTSZ)
#define VC_NCLUS     ((VC_BLOCKS - VC_DATA) / VC_SPC)
#define VC_EOC       0xFFFFu
#define VC_NONE      0xFFFFu

#define VC_NAME      48                               /* one path component */
#define VC_PATH      160
#define VC_NODES     400                              /* files and folders: 130 games with an image and a title each */
#define VC_POOL      8192u                            /* cluster numbers of all chains (32 MB of files) */
#define VC_DIRMAX    (16u * 1024u)                    /* a directory's entries, made up whole */
#define VC_PEND      64
#ifndef VC_FILEMAX
#define VC_FILEMAX   (256u * 1024u)                   /* the biggest file a commit hands over */
#endif

/* where the files are: the box's save store (or a test's) */
typedef struct {
    void *ctx;
    /* the i-th file to show (path "OPENMENU/SAVES/HDR-0001/SLOT1.VMU", size, the provider's id); false at the end */
    bool (*list)(void *ctx, int i, char *path, size_t cap, uint32_t *size, uint32_t *id);
    bool (*read)(void *ctx, uint32_t id, uint32_t off, uint8_t *buf, uint32_t n);
    /* a new or changed file, whole; *id: how read() finds it from now on (its size may differ: *size) */
    bool (*store)(void *ctx, const char *path, const uint8_t *data, uint32_t size, uint32_t *id, uint32_t *size_out);
    bool (*remove)(void *ctx, const char *path);
    bool (*accept)(void *ctx, const char *path);       /* kept by the provider (openMenu's folder now) */
    /* called between the files of a commit (and by the provider inside a long store or remove, when it likes): the
       Dreamcast's reads (vc_read) and writes (vc_write) may be answered there. NULL: not */
    void (*idle)(void *ctx);
} vc_prov_t;

typedef struct {
    char name[VC_NAME];
    int16_t parent;                                    /* -1 for the root */
    uint8_t dir, kept;                                 /* kept: the provider has it (else only in the overlay) */
    uint32_t size, id;
    uint32_t chain_at; uint16_t nclus;                 /* its clusters in pool[] */
} vc_node_t;

typedef struct { uint32_t lba; uint32_t slot; } vc_ov_t;  /* lba 0 = free */

typedef struct {
    vc_prov_t p;
    vc_node_t node[VC_NODES]; int nnode;
    uint16_t pool[VC_POOL]; uint32_t npool;
    /* the overlay: the Dreamcast's blocks, open addressing on lba */
    uint16_t *cl;                                      /* cluster -> its place in pool[] (VC_NONE: free), so a FAT block costs no search */
    uint16_t *pn;                                      /* place in pool[] -> the node */
    vc_ov_t *ov, *ov2; uint8_t **ovd; uint32_t ovcap, ovn, ovslots; uint32_t *ovfree; uint32_t nfree;
    uint8_t *dirbuf;                                   /* VC_DIRMAX: a directory made up */
    uint8_t *filebuf;                                  /* VC_FILEMAX: a file read for a commit (only there during one) */
    /* files stored by a commit that was then broken off: the layout does not know them, so if the Dreamcast deletes one
       before the next commit this is how it is found (VC_PEND paths; only there while there are any) */
    char (*pend)[VC_PATH]; int npend;
    uint32_t writes_since_commit;
    uint32_t nwrites;                                  /* blocks written in all: a commit sees by it that the card changed under it */
    uint32_t stored, removed, refused, too_big, bad_reads;   /* counts for the status line; bad_reads: the provider could not read */
} vc_t;

/* ---- the overlay ---- */
static inline uint32_t vc__h(uint32_t lba, uint32_t cap) { return (lba * 2654435761u) & (cap - 1); }
static inline uint8_t *vc__ov_get(vc_t *v, uint32_t lba) {
    if (!v->ovn || !lba) return NULL;                  /* 0 marks a free entry: block 0 (the MBR) is never held */
    for (uint32_t i = vc__h(lba, v->ovcap), k = 0; k < v->ovcap; k++, i = (i + 1) & (v->ovcap - 1)) {
        if (v->ov[i].lba == lba) return v->ovd[v->ov[i].slot];
        if (!v->ov[i].lba) return NULL;
    }
    return NULL;
}
static inline uint8_t *vc__ov_put(vc_t *v, uint32_t lba) {
    uint8_t *d = vc__ov_get(v, lba);
    if (d) return d;
    if (!v->nfree) return NULL;                                     /* full: the caller commits */
    uint8_t **m = &v->ovd[v->ovfree[v->nfree - 1]];                 /* a block's memory is only there while it is held */
    if (!*m && !(*m = VC_ALLOC(VC_BS))) return NULL;
    for (uint32_t i = vc__h(lba, v->ovcap); ; i = (i + 1) & (v->ovcap - 1))
        if (!v->ov[i].lba) { v->ov[i].lba = lba; v->ov[i].slot = v->ovfree[--v->nfree]; v->ovn++; return v->ovd[v->ov[i].slot]; }
}
/* drop blocks: the rest goes into the spare table (putting entries back into the same table left holes in
   front of others, which were then not found: the Dreamcast's own FAT blocks "disappeared" after a commit) */
static inline void vc__ov_drop_if(vc_t *v, bool (*drop)(vc_t *, uint32_t)) {
    vc_ov_t *o = v->ov, *n = v->ov2;
    memset(n, 0, sizeof *n * v->ovcap);
    for (uint32_t i = 0; i < v->ovcap; i++) {
        if (!o[i].lba) continue;
        if (drop(v, o[i].lba)) { VC_FREE(v->ovd[o[i].slot]); v->ovd[o[i].slot] = NULL; v->ovfree[v->nfree++] = o[i].slot; v->ovn--; continue; }
        uint32_t j = vc__h(o[i].lba, v->ovcap);
        while (n[j].lba) j = (j + 1) & (v->ovcap - 1);
        n[j] = o[i];
    }
    v->ov = n; v->ov2 = o;
}
static bool vc__drop_all(vc_t *v, uint32_t lba) { (void)v; (void)lba; return true; }

/* ---- the layout ---- */
static inline uint32_t vc_clus_lba(uint32_t c) { return VC_DATA + (c - 2u) * VC_SPC; }
static inline int vc__add_node(vc_t *v, const char *name, int parent, bool dir) {
    if (v->nnode >= VC_NODES) return -1;
    vc_node_t *n = &v->node[v->nnode];
    memset(n, 0, sizeof *n);
    snprintf(n->name, sizeof n->name, "%.*s", VC_NAME - 1, name);
    n->parent = (int16_t)parent; n->dir = dir;
    return v->nnode++;
}
static inline int vc__child(vc_t *v, int parent, const char *name) {
    for (int i = 0; i < v->nnode; i++) if (v->node[i].parent == parent && !strcasecmp(v->node[i].name, name)) return i;
    return -2;
}
static inline void vc__path(const vc_t *v, int i, char *out, size_t cap) {
    char tmp[VC_PATH + VC_NAME] = "";
    out[0] = 0;
    for (; i > 0; i = v->node[i].parent) {             /* node 0 is the root: no name, no slash */
        if (out[0]) snprintf(tmp, sizeof tmp, "%s/%s", v->node[i].name, out);
        else snprintf(tmp, sizeof tmp, "%s", v->node[i].name);
        snprintf(out, cap, "%.*s", (int)cap - 1, tmp);
    }
}
/* which node owns cluster c, and its place in the chain */
static inline int vc__owner(const vc_t *v, uint32_t c, uint32_t *idx) {
    if (c >= VC_NCLUS + 2 || v->cl[c] == VC_NONE) return -1;
    int i = v->pn[v->cl[c]];
    *idx = v->cl[c] - v->node[i].chain_at;
    return i;
}
/* after the nodes and their chains changed */
static inline void vc__index(vc_t *v) {
    memset(v->cl, 0xFF, sizeof(uint16_t) * (VC_NCLUS + 2));
    for (int i = 0; i < v->nnode; i++)
        for (uint32_t k = 0; k < v->node[i].nclus; k++) {
            uint32_t at = v->node[i].chain_at + k;
            if (v->pool[at] < VC_NCLUS + 2) { v->cl[v->pool[at]] = (uint16_t)at; v->pn[at] = (uint16_t)i; }
        }
}

/* ---- short names and directory entries ---- */
static inline bool vc__fits83(const char *n, uint8_t out[11]) {
    const char *dot = strrchr(n, '.');
    size_t bl = dot ? (size_t)(dot - n) : strlen(n), el = dot ? strlen(dot + 1) : 0;
    if (!bl || bl > 8 || el > 3 || (dot && !el) || strchr(n, '.') != dot) return false;
    memset(out, ' ', 11);
    for (size_t i = 0; i < bl + (dot ? el + 1 : 0); i++) {
        char c = n[i];
        if (dot && n + i == dot) continue;
        if (c >= 'a' && c <= 'z') return false;                 /* lower case needs a long name to keep it */
        if (!(isalnum((unsigned char)c) || strchr("$%'-_@~`!(){}^#&", c))) return false;
    }
    for (size_t i = 0; i < bl; i++) out[i] = (uint8_t)n[i];
    for (size_t i = 0; i < el; i++) out[8 + i] = (uint8_t)dot[1 + i];
    return true;
}
static inline void vc__alias(const char *n, int seq, uint8_t out[11]) {
    memset(out, ' ', 11);
    const char *dot = strrchr(n, '.');
    int k = 0;
    for (const char *c = n; *c && c != dot && k < 6; c++) {
        char ch = (char)toupper((unsigned char)*c);
        if (isalnum((unsigned char)ch)) out[k++] = (uint8_t)ch;
    }
    if (!k) out[k++] = '_';
    char num[8]; int nl = snprintf(num, sizeof num, "~%d", seq);
    if (k + nl > 8) k = 8 - nl;
    memcpy(out + k, num, (size_t)nl);
    if (dot) for (int i = 0; i < 3 && dot[1 + i]; i++) out[8 + i] = (uint8_t)toupper((unsigned char)dot[1 + i]);
}
static inline uint8_t vc__lfn_sum(const uint8_t s[11]) { uint8_t c = 0; for (int i = 0; i < 11; i++) c = (uint8_t)(((c & 1) << 7) + (c >> 1) + s[i]); return c; }
static inline void vc__short_ent(uint8_t *e, const uint8_t s[11], bool dir, uint16_t clus, uint32_t size) {
    memset(e, 0, 32);
    memcpy(e, s, 11);
    e[11] = dir ? 0x10 : 0x20;
    uint16_t t = (12u << 11), d = (uint16_t)(((2026 - 1980) << 9) | (12 << 5) | 14);
    e[14] = (uint8_t)t; e[15] = (uint8_t)(t >> 8); e[16] = (uint8_t)d; e[17] = (uint8_t)(d >> 8);
    e[18] = e[16]; e[19] = e[17]; e[22] = e[14]; e[23] = e[15]; e[24] = e[16]; e[25] = e[17];
    e[26] = (uint8_t)clus; e[27] = (uint8_t)(clus >> 8);
    if (!dir) { e[28] = (uint8_t)size; e[29] = (uint8_t)(size >> 8); e[30] = (uint8_t)(size >> 16); e[31] = (uint8_t)(size >> 24); }
}
/* the bytes a name's entries take */
static inline uint32_t vc__ent_len(const char *name) { uint8_t s[11]; return vc__fits83(name, s) ? 32u : ((uint32_t)strlen(name) + 12u) / 13u * 32u + 32u; }
/* one child's entries (long name parts, then the short one); returns bytes written (0 = no room) */
static inline uint32_t vc__ents(vc_t *v, int child, int seq, uint8_t *out, uint32_t room) {
    const vc_node_t *n = &v->node[child];
    uint8_t s[11];
    bool plain = vc__fits83(n->name, s);
    uint32_t nl = (uint32_t)strlen(n->name), parts = plain ? 0 : (nl + 12) / 13, need = (parts + 1) * 32;
    if (need > room) return 0;
    if (!plain) vc__alias(n->name, seq, s);
    uint8_t sum = vc__lfn_sum(s);
    for (uint32_t p = parts; p >= 1; p--) {                 /* the last part first */
        uint8_t *e = out + (parts - p) * 32;
        memset(e, 0xFF, 32);
        e[0] = (uint8_t)(p | (p == parts ? 0x40 : 0)); e[11] = 0x0F; e[12] = 0; e[13] = sum; e[26] = 0; e[27] = 0;
        static const uint8_t at[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
        for (uint32_t k = 0; k < 13; k++) {
            uint32_t ci = (p - 1) * 13 + k;
            uint16_t ch = ci < nl ? (uint8_t)n->name[ci] : ci == nl ? 0 : 0xFFFF;
            e[at[k]] = (uint8_t)ch; e[at[k] + 1] = (uint8_t)(ch >> 8);
        }
    }
    vc__short_ent(out + parts * 32, s, n->dir, n->nclus ? v->pool[n->chain_at] : 0, n->size);
    return need;
}
/* a directory's whole listing into dirbuf; returns its bytes */
static inline uint32_t vc__dir_make(vc_t *v, int d) {
    uint8_t *b = v->dirbuf; uint32_t o = 0;
    memset(b, 0, VC_DIRMAX);
    if (d > 0) {                                       /* "." and ".." (not in the root) */
        uint8_t s[11];
        memset(s, ' ', 11); s[0] = '.';
        vc__short_ent(b, s, true, v->pool[v->node[d].chain_at], 0);
        s[1] = '.';
        int pa = v->node[d].parent;
        vc__short_ent(b + 32, s, true, pa > 0 ? v->pool[v->node[pa].chain_at] : 0, 0);
        o = 64;
    }
    int seq = 1;
    for (int i = 0; i < v->nnode; i++) {
        if (v->node[i].parent != d || i == d) continue;
        uint32_t k = vc__ents(v, i, seq++, b + o, VC_DIRMAX - o);
        if (!k) break;
        o += k;
    }
    return o;
}

/* ---- making blocks ---- */
static inline uint16_t vc__fat_gen(vc_t *v, uint32_t c) {
    if (c == 0) return 0xFFF8;
    if (c == 1) return 0xFFFF;
    uint32_t k; int o = vc__owner(v, c, &k);
    if (o < 0) return 0;
    const vc_node_t *n = &v->node[o];
    return k + 1 < n->nclus ? v->pool[n->chain_at + k + 1] : VC_EOC;
}
/* false: the provider could not read a file's bytes (never zeros in their place: openMenu would restore them) */
static inline bool vc__gen(vc_t *v, uint32_t lba, uint8_t *b) {
    memset(b, 0, VC_BS);
    if (lba == 0) {                                    /* MBR: one FAT16 (LBA) partition */
        uint8_t *p = b + 0x1BE;
        p[0] = 0; p[1] = 0xFE; p[2] = 0xFF; p[3] = 0xFF; p[4] = 0x0E; p[5] = 0xFE; p[6] = 0xFF; p[7] = 0xFF;
        p[8] = (uint8_t)VC_PART; p[9] = (uint8_t)(VC_PART >> 8); p[10] = (uint8_t)(VC_PART >> 16); p[11] = (uint8_t)(VC_PART >> 24);
        p[12] = (uint8_t)VC_PSECT; p[13] = (uint8_t)(VC_PSECT >> 8); p[14] = (uint8_t)(VC_PSECT >> 16); p[15] = (uint8_t)(VC_PSECT >> 24);
        b[510] = 0x55; b[511] = 0xAA;
        return true;
    }
    if (lba < VC_PART) return true;
    if (lba == VC_PART) {                              /* the FAT16 boot sector */
        static const uint8_t j[3] = { 0xEB, 0x3C, 0x90 };
        memcpy(b, j, 3); memcpy(b + 3, "DCPLINK ", 8);
        b[11] = 0x00; b[12] = 0x02; b[13] = VC_SPC; b[14] = VC_RSVD; b[16] = VC_NFAT;
        b[17] = (uint8_t)VC_ROOTENT; b[18] = (uint8_t)(VC_ROOTENT >> 8); b[21] = 0xF8;
        b[22] = (uint8_t)VC_FATSZ; b[23] = 0; b[24] = 63; b[26] = 255;
        b[28] = (uint8_t)VC_PART; b[29] = (uint8_t)(VC_PART >> 8);
        b[32] = (uint8_t)VC_PSECT; b[33] = (uint8_t)(VC_PSECT >> 8); b[34] = (uint8_t)(VC_PSECT >> 16); b[35] = (uint8_t)(VC_PSECT >> 24);
        b[36] = 0x80; b[38] = 0x29; b[39] = 0x31; b[40] = 0x0C; b[41] = 0xDC; b[42] = 0x26;
        memcpy(b + 43, "DCPICOLINK ", 11); memcpy(b + 54, "FAT16   ", 8);
        b[510] = 0x55; b[511] = 0xAA;
        return true;
    }
    if (lba < VC_FAT1) return true;
    if (lba < VC_ROOT) {                               /* a FAT block (the second FAT is the first) */
        uint32_t s = (lba - VC_FAT1) % VC_FATSZ;
        for (uint32_t i = 0; i < 256; i++) { uint16_t e = vc__fat_gen(v, s * 256 + i); b[2 * i] = (uint8_t)e; b[2 * i + 1] = (uint8_t)(e >> 8); }
        return true;
    }
    if (lba < VC_DATA) {                               /* the root directory */
        uint32_t n = vc__dir_make(v, 0), off = (lba - VC_ROOT) * VC_BS;
        if (off < n) memcpy(b, v->dirbuf + off, n - off < VC_BS ? n - off : VC_BS);
        return true;
    }
    uint32_t c = 2 + (lba - VC_DATA) / VC_SPC, in = (lba - VC_DATA) % VC_SPC, k;
    int o = vc__owner(v, c, &k);
    if (o < 0) return true;
    const vc_node_t *n = &v->node[o];
    uint32_t off = k * VC_CLUS + in * VC_BS;
    if (n->dir) {
        uint32_t len = vc__dir_make(v, o);
        if (off < len) memcpy(b, v->dirbuf + off, len - off < VC_BS ? len - off : VC_BS);
    } else if (off < n->size && n->kept) {
        uint32_t len = n->size - off < VC_BS ? n->size - off : VC_BS;
        if (!v->p.read(v->p.ctx, n->id, off, b, len)) { v->bad_reads++; return false; }
    }
    return true;
}
/* a block as the Dreamcast sees it */
static inline bool vc_read(vc_t *v, uint32_t lba, uint8_t *b) {
    if (lba >= VC_BLOCKS) return false;
    if (lba >= VC_FAT2 && lba < VC_ROOT) lba -= VC_FATSZ;   /* the second FAT reads as the first */
    const uint8_t *o = vc__ov_get(v, lba);
    if (o) { memcpy(b, o, VC_BS); return true; }
    return vc__gen(v, lba, b);
}
/* false: no room left (the caller commits, then tries again) */
static inline bool vc_write(vc_t *v, uint32_t lba, const uint8_t *b) {
    if (lba >= VC_BLOCKS) return false;
    if (!lba || (lba >= VC_FAT2 && lba < VC_ROOT)) return true;   /* the MBR stays as it is; the second FAT is not kept */
    uint8_t *o = vc__ov_put(v, lba);
    if (!o) return false;
    memcpy(o, b, VC_BS);
    v->writes_since_commit++; v->nwrites++;
    return true;
}
static inline uint32_t vc_room(const vc_t *v) { return v->nfree; }

/* ---- laying out anew from the provider ---- */
static inline bool vc__alloc(vc_t *v, int i, uint32_t nclus, uint16_t *next) {
    vc_node_t *n = &v->node[i];
    n->chain_at = v->npool; n->nclus = (uint16_t)nclus;
    if (v->npool + nclus > VC_POOL || *next + nclus > VC_NCLUS + 2) { n->nclus = 0; return false; }
    for (uint32_t k = 0; k < nclus; k++) v->pool[v->npool++] = (uint16_t)(*next)++;
    return true;
}
static inline int vc__mkpath(vc_t *v, const char *path, bool *made_file) {
    char comp[VC_NAME]; int parent = 0; const char *p = path;
    *made_file = false;
    while (*p) {
        const char *s = strchr(p, '/');
        size_t l = s ? (size_t)(s - p) : strlen(p);
        if (!l || l >= VC_NAME) return -1;
        memcpy(comp, p, l); comp[l] = 0;
        int c = vc__child(v, parent, comp);
        if (c < 0) { c = vc__add_node(v, comp, parent, s != NULL); if (c < 0) return -1; if (!s) *made_file = true; }
        parent = c;
        p = s ? s + 1 : p + l;
    }
    return parent;
}
static inline void vc__place(vc_t *v);
static inline int vc_rebuild(vc_t *v) {
    v->nnode = 0;
    vc__add_node(v, "", -1, true);                     /* the root (no clusters: the fixed root area) */
    char path[VC_PATH]; uint32_t size, id; int nfiles = 0;
    for (int i = 0; v->p.list(v->p.ctx, i, path, sizeof path, &size, &id); i++) {
        bool made; int n = vc__mkpath(v, path, &made);
        if (n < 0 || !made) continue;
        v->node[n].size = size; v->node[n].id = id; v->node[n].kept = 1; nfiles++;
    }
    vc__place(v);
    return nfiles;
}
/* a file that came from elsewhere (the cloud): only right before vc_fresh, which gives it its place. False: no room */
static inline bool vc_add(vc_t *v, const char *path, uint32_t size, uint32_t id) {
    bool made; int n = vc__mkpath(v, path, &made);
    if (n < 0) return false;
    v->node[n].size = size; v->node[n].id = id; v->node[n].kept = 1;
    return true;
}
/* the Dreamcast starts the card anew (no program has it mounted): laid out afresh from the files known here, so
   nothing written is held any more. Quick (no provider). Not with writes still to be handed over. */
static inline bool vc_fresh(vc_t *v) {
    if (v->writes_since_commit) return false;
    int16_t *to = VC_ALLOC(sizeof(int16_t) * VC_NODES);
    if (!to) return false;
    int n = 1;                                         /* parents come before their children; files not kept go */
    for (int i = 1; i < v->nnode; i++) {
        if (!v->node[i].dir && !v->node[i].kept) continue;
        vc_node_t nd = v->node[i];
        nd.parent = to[nd.parent > 0 ? nd.parent : 0];
        to[i] = (int16_t)n; v->node[n++] = nd;
    }
    v->nnode = n;
    VC_FREE(to);
    vc__place(v);
    return true;
}
/* clusters for every node, in a row; what was written is forgotten */
static inline void vc__place(vc_t *v) {
    v->npool = 0;
    for (int i = 0; i < v->nnode; i++) v->node[i].nclus = 0;
    uint16_t next = 2;
    for (int i = 1; i < v->nnode; i++) {               /* directories: as many clusters as their listing needs */
        if (!v->node[i].dir) continue;
        uint32_t len = 64;
        for (int k = 0; k < v->nnode; k++) if (v->node[k].parent == i && k != i) len += vc__ent_len(v->node[k].name);
        vc__alloc(v, i, (len + VC_CLUS - 1) / VC_CLUS, &next);
    }
    for (int i = 1; i < v->nnode; i++) if (!v->node[i].dir && v->node[i].size) vc__alloc(v, i, (v->node[i].size + VC_CLUS - 1) / VC_CLUS, &next);
    vc__index(v);
    vc__ov_drop_if(v, vc__drop_all);
    v->writes_since_commit = 0;
}

/* ---- reading the card as the Dreamcast left it ---- */
static inline uint16_t vc__fat_view(vc_t *v, uint16_t c) {
    const uint8_t *o = vc__ov_get(v, VC_FAT1 + c / 256u);     /* one entry, not a whole made-up block for each */
    return o ? (uint16_t)(o[(c % 256u) * 2] | o[(c % 256u) * 2 + 1] << 8) : vc__fat_gen(v, c);
}
typedef struct { char path[VC_PATH]; uint16_t first; uint32_t size; uint8_t dir; int16_t parent; uint32_t chain_at; uint16_t nclus; } vc_pf_t;
typedef struct { vc_pf_t *f; int n, cap; uint16_t *pool; uint32_t npool; bool full; } vc_parse_t;   /* full: more on the card than fits here */
static inline uint32_t vc__chain(vc_t *v, vc_parse_t *ps, uint16_t first) {
    uint32_t n = 0;
    for (uint16_t c = first; c >= 2 && c < VC_NCLUS + 2 && n < 4096; c = vc__fat_view(v, c)) {
        if (ps->npool >= VC_POOL) { ps->full = true; break; }
        ps->pool[ps->npool++] = c; n++;
    }
    return n;
}
/* one directory's entries (root: d_first 0) into ps; recursive over its subdirectories */
static inline void vc__parse_dir(vc_t *v, vc_parse_t *ps, int pidx, uint16_t d_first, const char *dpath, int depth) {
    if (depth > 8) return;
    uint8_t b[VC_BS]; char lfn[VC_NAME * 2]; bool have_lfn = false; uint8_t lfn_sum = 0;
    uint32_t nblk; uint32_t at = ps->npool;
    uint32_t nch = 0;
    if (!d_first) nblk = VC_ROOTSZ;
    else { nch = vc__chain(v, ps, d_first); nblk = nch * VC_SPC; }
    for (uint32_t bi = 0; bi < nblk; bi++) {
        uint32_t lba = !d_first ? VC_ROOT + bi : vc_clus_lba(ps->pool[at + bi / VC_SPC]) + bi % VC_SPC;
        vc_read(v, lba, b);
        for (int e = 0; e < 16; e++) {
            uint8_t *x = b + e * 32;
            if (x[0] == 0) return;                     /* the end of the listing */
            if (x[0] == 0xE5) { have_lfn = false; continue; }
            if (x[11] == 0x0F) {                       /* a long name part */
                static const uint8_t pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
                int seq = x[0] & 0x1F;
                if (x[0] & 0x40) { memset(lfn, 0, sizeof lfn); have_lfn = true; lfn_sum = x[13]; }
                for (int k = 0; k < 13; k++) {
                    int ci = (seq - 1) * 13 + k;
                    uint16_t ch = (uint16_t)(x[pos[k]] | x[pos[k] + 1] << 8);
                    if (ci < (int)sizeof lfn - 1 && ch && ch != 0xFFFF) lfn[ci] = ch < 128 ? (char)ch : '_';
                }
                continue;
            }
            if (x[11] & 0x08) { have_lfn = false; continue; }   /* the volume label */
            char nm[VC_NAME * 2];
            if (have_lfn && vc__lfn_sum(x) == lfn_sum) snprintf(nm, sizeof nm, "%s", lfn);
            else {                                     /* the short name, with the lower-case bits KallistiOS and Windows set */
                char base[9], ext[4]; int bl = 0, el = 0;
                for (int k = 0; k < 8 && x[k] != ' '; k++) base[bl++] = (char)((x[12] & 0x08) ? tolower(x[k]) : x[k]);
                for (int k = 8; k < 11 && x[k] != ' '; k++) ext[el++] = (char)((x[12] & 0x10) ? tolower(x[k]) : x[k]);
                base[bl] = 0; ext[el] = 0;
                if (base[0] == 0x05) base[0] = (char)0xE5;
                snprintf(nm, sizeof nm, "%s%s%s", base, el ? "." : "", ext);
            }
            have_lfn = false;
            if (!strcmp(nm, ".") || !strcmp(nm, "..")) continue;
            if (ps->n >= ps->cap) { ps->full = true; return; }
            vc_pf_t *f = &ps->f[ps->n];
            memset(f, 0, sizeof *f);
            snprintf(f->path, sizeof f->path, "%s%s%.*s", dpath, dpath[0] ? "/" : "", (int)(VC_NAME - 1), nm);
            f->dir = (x[11] & 0x10) != 0;
            f->first = (uint16_t)(x[26] | x[27] << 8);
            f->size = (uint32_t)x[28] | (uint32_t)x[29] << 8 | (uint32_t)x[30] << 16 | (uint32_t)x[31] << 24;
            f->parent = (int16_t)pidx;
            f->chain_at = ps->npool;
            f->nclus = (uint16_t)vc__chain(v, ps, f->first);
            int me = ps->n++;
            if (f->dir && f->first >= 2) {
                char sub[VC_PATH]; snprintf(sub, sizeof sub, "%s", f->path);
                vc__parse_dir(v, ps, me, f->first, sub, depth + 1);
            }
        }
    }
}
static inline int vc__node_by_path(vc_t *v, const char *path) {
    char p[VC_PATH];
    for (int i = 1; i < v->nnode; i++) { vc__path(v, i, p, sizeof p); if (!strcasecmp(p, path)) return i; }
    return -1;
}
static inline bool vc__ov_in_chain(vc_t *v, const uint16_t *ch, uint32_t n) {
    for (uint32_t k = 0; k < n; k++)
        for (uint32_t s = 0; s < VC_SPC; s++) if (vc__ov_get(v, vc_clus_lba(ch[k]) + s)) return true;
    return false;
}
/* the clusters of files the provider took: their blocks are served by it now */
static bool vc__drop_kept(vc_t *v, uint32_t lba) {
    if (lba < VC_DATA) return false;
    uint32_t k; int o = vc__owner(v, 2 + (lba - VC_DATA) / VC_SPC, &k);
    /* only as far as the file's size: KallistiOS writes a file's data first and its size after, so a commit in the
       middle of a file sees "0 bytes" with the first cluster already there */
    return o >= 0 && !v->node[o].dir && v->node[o].kept && k * VC_CLUS + (lba - VC_DATA) % VC_SPC * VC_BS < v->node[o].size;
}

/* held, but no different from what would be made up: KallistiOS writes a whole cluster of zeros for every new
   folder, and the FAT blocks of known chains come out the same. Held for good, 15 games filled the overlay. */
static bool vc__drop_same(vc_t *v, uint32_t lba) {
    uint8_t b[VC_BS]; const uint8_t *o = vc__ov_get(v, lba);
    if (!o) return false;
    return vc__gen(v, lba, b) && !memcmp(o, b, VC_BS);
}

/* hand the Dreamcast's changes to the provider; returns files stored + removed, -1 on no memory, VC_AGAIN when the
   Dreamcast wrote meanwhile (p.idle): what is stored by then is stored, the card stays as it is and the next commit
   goes over all of it again; VC_FULL: more files and folders than the box can keep track of (nothing is removed then) */
#define VC_AGAIN (-3)
#define VC_FULL  (-4)
static inline bool vc__pend(vc_t *v, const char *path) {
    if (!v->pend && !(v->pend = VC_ALLOC(VC_PEND * sizeof *v->pend))) return false;
    for (int i = 0; i < v->npend; i++) if (!strcasecmp(v->pend[i], path)) return true;
    if (v->npend == VC_PEND) return false;
    snprintf(v->pend[v->npend++], VC_PATH, "%s", path);
    return true;
}
static inline int vc_commit(vc_t *v) {
    vc_parse_t ps = { 0 };
    ps.cap = VC_NODES - 1;                             /* node 0 is the root */
    ps.f = VC_ALLOC(sizeof(vc_pf_t) * (size_t)ps.cap);
    ps.pool = VC_ALLOC(sizeof(uint16_t) * VC_POOL);
    if (!ps.f || !ps.pool) { VC_FREE(ps.f); VC_FREE(ps.pool); return -1; }
    const uint32_t w0 = v->nwrites;                    /* the card this commit is about */
    vc__parse_dir(v, &ps, -1, 0, "", 0);
#ifdef VC_DEBUG
    for (int i = 0; i < ps.n; i++) printf("  parsed %s%s first %u size %u clus %u parent %d\n", ps.f[i].path, ps.f[i].dir ? "/" : "", ps.f[i].first, ps.f[i].size, ps.f[i].nclus, ps.f[i].parent);
#endif
    int changes = 0; uint32_t fcap = 0; bool nomem = false;
    uint8_t *kept = VC_ALLOC((size_t)ps.n + 1); uint32_t *ids = VC_ALLOC(sizeof(uint32_t) * ((size_t)ps.n + 1)), *sizes = VC_ALLOC(sizeof(uint32_t) * ((size_t)ps.n + 1));
    if (!kept || !ids || !sizes) { VC_FREE(kept); VC_FREE(ids); VC_FREE(sizes); VC_FREE(ps.f); VC_FREE(ps.pool); return -1; }
    for (int i = 0; i < ps.n; i++) {
        vc_pf_t *f = &ps.f[i];
        if (f->dir || !f->size || !v->p.accept(v->p.ctx, f->path)) continue;   /* an empty file has nothing to keep (and is no fault) */
        if (v->p.idle) v->p.idle(v->p.ctx);
        if (v->nwrites != w0) break;
        int o = vc__node_by_path(v, f->path);
        const uint16_t *ch = ps.pool + f->chain_at;
        bool same = o >= 0 && v->node[o].kept && v->node[o].size == f->size && v->node[o].nclus == f->nclus &&
                    !memcmp(v->pool + v->node[o].chain_at, ch, sizeof(uint16_t) * f->nclus) && !vc__ov_in_chain(v, ch, f->nclus);
        if (same) { kept[i] = 1; ids[i] = v->node[o].id; sizes[i] = v->node[o].size; continue; }
        if (f->size > VC_FILEMAX || (uint32_t)f->nclus * VC_CLUS < f->size) { v->too_big++; continue; }
        if (f->size > fcap) {                          /* only as much as the biggest file that changed */
            VC_FREE(v->filebuf); fcap = (f->size + 4095u) & ~4095u;
            v->filebuf = VC_ALLOC(fcap);
            if (!v->filebuf) { nomem = true; break; }
        }
        uint8_t b[VC_BS]; bool whole = true;
        for (uint32_t off = 0; off < f->size && whole; off += VC_BS) {
            whole = vc_read(v, vc_clus_lba(ch[off / VC_CLUS]) + (off % VC_CLUS) / VC_BS, b);
            memcpy(v->filebuf + off, b, f->size - off < VC_BS ? f->size - off : VC_BS);
        }
        if (o < 0 || !v->node[o].kept) (void)vc__pend(v, f->path);   /* before it is stored. Too many new files at once: only worth something if this commit is broken off */
        uint32_t id = 0, sz = f->size;
        if (whole && v->p.store(v->p.ctx, f->path, v->filebuf, f->size, &id, &sz)) { kept[i] = 1; ids[i] = id; sizes[i] = sz; v->stored++; changes++; }
        else v->refused++;
    }
    if (nomem || ps.full || v->nwrites != w0) {        /* nothing is forgotten: the next commit goes over all of it again */
        VC_FREE(kept); VC_FREE(ids); VC_FREE(sizes); VC_FREE(ps.f); VC_FREE(ps.pool); VC_FREE(v->filebuf); v->filebuf = NULL;
        return nomem ? -1 : v->nwrites != w0 ? VC_AGAIN : VC_FULL;
    }
    /* deleted: kept before, not on the card now */
    for (int i = 1; i < v->nnode && v->nwrites == w0; i++) {
        if (v->node[i].dir || !v->node[i].kept) continue;
        if (v->p.idle) v->p.idle(v->p.ctx);
        char p[VC_PATH]; vc__path(v, i, p, sizeof p);
        bool there = false;
        for (int k = 0; k < ps.n && !there; k++) there = !ps.f[k].dir && !strcasecmp(ps.f[k].path, p);
        if (!there && v->p.remove(v->p.ctx, p)) { v->removed++; changes++; }
    }
    for (int i = 0; i < v->npend && v->nwrites == w0; i++) {       /* ... or stored by a commit that was broken off */
        bool there = false;
        for (int k = 0; k < ps.n && !there; k++) there = !ps.f[k].dir && !strcasecmp(ps.f[k].path, v->pend[i]);
        int o = there ? -1 : vc__node_by_path(v, v->pend[i]);          /* one the layout has as kept: above */
        if (!there && !(o >= 0 && v->node[o].kept) && v->p.remove(v->p.ctx, v->pend[i])) { v->removed++; changes++; }
    }
    if (v->nwrites != w0) {
        VC_FREE(kept); VC_FREE(ids); VC_FREE(sizes); VC_FREE(ps.f); VC_FREE(ps.pool); VC_FREE(v->filebuf); v->filebuf = NULL;
        return VC_AGAIN;
    }
    /* the card as the Dreamcast left it is the layout now (no idle from here on) */
    v->nnode = 0; v->npool = 0; v->npend = 0; VC_FREE(v->pend); v->pend = NULL;
    vc__add_node(v, "", -1, true);
    for (int i = 0; i < ps.n && v->nnode < VC_NODES; i++) {
        vc_pf_t *f = &ps.f[i];
        const char *nm = strrchr(f->path, '/'); nm = nm ? nm + 1 : f->path;
        int n = vc__add_node(v, nm, f->parent < 0 ? 0 : f->parent + 1, f->dir);   /* entry i of the listing is node i + 1 */
        if (n < 0) break;
        vc_node_t *nd = &v->node[n];
        nd->size = f->dir ? 0 : (kept[i] ? sizes[i] : f->size); nd->id = ids[i]; nd->kept = kept[i];
        nd->chain_at = v->npool; nd->nclus = f->nclus;
        if (v->npool + f->nclus <= VC_POOL) { memcpy(v->pool + v->npool, ps.pool + f->chain_at, sizeof(uint16_t) * f->nclus); v->npool += f->nclus; }
        else nd->nclus = 0;
    }
    vc__index(v);
    vc__ov_drop_if(v, vc__drop_kept);
    vc__ov_drop_if(v, vc__drop_same);
    v->writes_since_commit = 0;
    VC_FREE(kept); VC_FREE(ids); VC_FREE(sizes); VC_FREE(ps.f); VC_FREE(ps.pool); VC_FREE(v->filebuf); v->filebuf = NULL;
    return changes;
}

static inline void vc_free(vc_t *v) {
    for (uint32_t i = 0; v->ovd && i < v->ovslots; i++) VC_FREE(v->ovd[i]);
    VC_FREE(v->ov); VC_FREE(v->ov2); VC_FREE(v->cl); VC_FREE(v->pn); VC_FREE(v->ovd); VC_FREE(v->ovfree); VC_FREE(v->dirbuf); VC_FREE(v->filebuf); VC_FREE(v->pend);
    memset(v, 0, sizeof *v);
}
/* ovblocks: how many written blocks to hold (384 = 192 KB: a VMU image, the FAT and the folders) */
static inline bool vc_init(vc_t *v, const vc_prov_t *p, uint32_t ovblocks) {
    memset(v, 0, sizeof *v);
    v->p = *p;
    for (v->ovcap = 64; v->ovcap < ovblocks * 2; v->ovcap *= 2) { }   /* the table at most half full */
    v->ovslots = ovblocks;
    v->ov = VC_ALLOC(sizeof(vc_ov_t) * v->ovcap);
    v->ov2 = VC_ALLOC(sizeof(vc_ov_t) * v->ovcap);
    v->cl = VC_ALLOC(sizeof(uint16_t) * (VC_NCLUS + 2));
    v->pn = VC_ALLOC(sizeof(uint16_t) * VC_POOL);
    v->ovd = VC_ALLOC(sizeof(uint8_t *) * v->ovslots);
    if (v->ovd) memset(v->ovd, 0, sizeof(uint8_t *) * v->ovslots);
    v->ovfree = VC_ALLOC(sizeof(uint32_t) * v->ovslots);
    v->dirbuf = VC_ALLOC(VC_DIRMAX);
    if (!v->ov || !v->ov2 || !v->cl || !v->pn || !v->ovd || !v->ovfree || !v->dirbuf) return false;
    for (uint32_t i = 0; i < v->ovslots; i++) v->ovfree[v->nfree++] = v->ovslots - 1 - i;
    vc_rebuild(v);
    return true;
}
