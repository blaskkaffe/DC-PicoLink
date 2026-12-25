/*
 * The virtual SD card on the real save store, with the Dreamcast using the card in the middle of a commit: every
 * flash erase (and every gap between files) lets it read, write, rename and delete files. What it reads must be what it wrote; when
 * it is quiet, the store must have exactly its files; the store must still be whole after a restart. And no gap
 * between two chances to answer may hold more flash work than KallistiOS waits for. Built by run-tests.sh when
 * IDF_PATH is set (FatFs).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "ff.h"
#include "diskio.h"
static int fails;
#define CHECK(c) do { if (!(c)) { if (fails++ < 20) printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
#define VC_FILEMAX (128u * 1024u)
#include "../savestore_model.h"
#include "../vcard_model.h"

/* ---- flash: a W25Q's typical times ---- */
#define FLS 0xE0000u
static uint8_t fl[FLS]; static uint32_t work_us, gap_max; static uint64_t work_all;
static bool committing; static int depth;
static void work(uint32_t us) { if (!committing || depth) return; work_us += us; work_all += us; if (work_us > gap_max) gap_max = work_us; }
static bool fl_rd(void *c, uint32_t o, void *b, size_t n) { (void)c; memcpy(b, fl + o, n); work(20 + (uint32_t)n / 20); return true; }
static bool fl_wr(void *c, uint32_t o, const void *b, size_t n) { (void)c; for (size_t i = 0; i < n; i++) { if ((fl[o + i] & ((const uint8_t *)b)[i]) != ((const uint8_t *)b)[i]) { fails++; } fl[o + i] &= ((const uint8_t *)b)[i]; } work(50 + (uint32_t)(n + 255) / 256 * 600); return true; }
static bool fl_er(void *c, uint32_t o) { (void)c; memset(fl + o, 0xFF, SS_SECTOR); work(45000); return true; }
static void dc_turn(void);
static void f_idle(void *c) { (void)c; work_us = 0; dc_turn(); work_us = 0; }

/* ---- the provider, as vcard.c and cloudsave.c do it ---- */
static ss_t st; static vc_t v;
static char fpath[400][VC_PATH]; static int nfile;
static int file_id(const char *p) { for (int i = 0; i < nfile; i++) if (!strcasecmp(fpath[i], p)) return i; if (nfile == 400) return -1; snprintf(fpath[nfile], VC_PATH, "%s", p); return nfile++; }
static void key_of(const char *p, char *k) { char u[VC_PATH]; size_t n = 0; for (; p[n]; n++) u[n] = (char)(p[n] >= 'a' && p[n] <= 'z' ? p[n] - 32 : p[n]); snprintf(k, SS_KEY, "@%016llx", (unsigned long long)ss_hash((uint8_t *)u, n)); }
static bool p_list(void *c, int want, char *o, size_t cap, uint32_t *s, uint32_t *id) {
    (void)c; static uint32_t at; if (!want) at = 0;
    for (; at < st.ns; at++) { ss_save_t sv = st.sv[at]; const uint8_t *m; uint16_t ml; if (ss_newest(&st, sv.key, NULL) != sv.ver || !ss__save_hashes(&st, &sv, &m, &ml) || !ml || ml >= cap) continue;
        memcpy(o, m, ml); o[ml] = 0; *s = sv.size; *id = (uint32_t)file_id(o); at++; return true; }
    return false; }
static bool dead_block; 
static bool p_read(void *c, uint32_t id, uint32_t off, uint8_t *b, uint32_t n) {
    (void)c; char k[SS_KEY]; static uint64_t hh[SS_MAX_BLOCKS]; uint32_t nb; uint8_t blk[512]; key_of(fpath[id], k);
    if (dead_block || ss_hashes(&st, k, hh, &nb) || off / 512 >= nb || !ss_block(&st, hh[off / 512], blk)) return false;
    memcpy(b, blk, n); return true; }
static bool p_store(void *c, const char *p, const uint8_t *d, uint32_t n, uint32_t *id, uint32_t *so) { (void)c; char k[SS_KEY]; key_of(p, k); uint32_t ver; int r = ss_put(&st, k, p, (uint16_t)strlen(p), d, n, 0, &ver); if (r) { printf("put %s: %d\n", p, r); return false; } *id = (uint32_t)file_id(p); *so = n; return true; }
static bool p_remove(void *c, const char *p) { (void)c; char k[SS_KEY]; key_of(p, k); return ss_delete(&st, k) == SS_OK; }
static bool p_accept(void *c, const char *p) { (void)c; return !strncasecmp(p, "OPENMENU/", 9); }

/* ---- FatFs on it ---- */
static int commit(void) { committing = true; work_us = 0; int r = vc_commit(&v); committing = false; return r; }
DRESULT disk_read(BYTE pd, BYTE *b, LBA_t l, UINT n) { (void)pd; for (UINT i = 0; i < n; i++) if (!vc_read(&v, (uint32_t)l + i, b + 512 * i)) return RES_ERROR; return RES_OK; }
DRESULT disk_write(BYTE pd, const BYTE *b, LBA_t l, UINT n) { (void)pd; for (UINT i = 0; i < n; i++) if (!vc_write(&v, (uint32_t)l + i, b + 512 * i)) { if (committing) return RES_ERROR; int r = commit(); if (r < 0 && r != VC_AGAIN) return RES_ERROR; if (!vc_write(&v, (uint32_t)l + i, b + 512 * i)) return RES_ERROR; } return RES_OK; }
DSTATUS disk_status(BYTE p) { (void)p; return 0; }
DSTATUS disk_initialize(BYTE p) { (void)p; return 0; }
DRESULT disk_ioctl(BYTE p, BYTE c, void *b) { (void)p; if (c == GET_SECTOR_COUNT) *(LBA_t *)b = VC_BLOCKS; else if (c == GET_SECTOR_SIZE) *(WORD *)b = 512; else if (c == GET_BLOCK_SIZE) *(DWORD *)b = 1; return RES_OK; }
const PARTITION VolToPart[FF_VOLUMES] = { { 0, 0 }, { 1, 0 } };
DWORD get_fattime(void) { return 0x5D960000u; }
void *ff_memalloc(UINT n) { return malloc(n); }
void ff_memfree(void *p) { free(p); }

/* ---- the Dreamcast: files it knows the content of ---- */
#define NF 24
static struct { char p[80]; bool there; uint32_t n; int seed; } ref[NF];
static uint8_t d[131072], rb[131072];
static void fill(int seed, uint32_t n) { uint32_t x = (uint32_t)seed * 2654435761u | 1; for (uint32_t i = 0; i < n; i++) { if (i / 512 % 5 == (uint32_t)seed % 5) x = x * 1103515245u + 12345; d[i] = (uint8_t)(i / 512 % 5 == (uint32_t)seed % 5 ? x >> 16 : i / 512); } }
static FATFS fs; static uint32_t turns, ops, busy_ops; static int quiet;
static void verify(int i) { FIL f; UINT r = 0; FRESULT e = f_open(&f, ref[i].p, FA_READ); if (!ref[i].there) { CHECK(e != FR_OK); if (!e) f_close(&f); return; } CHECK(e == FR_OK); if (e) return; CHECK(f_read(&f, rb, sizeof rb, &r) == FR_OK && r == ref[i].n); f_close(&f); fill(ref[i].seed, ref[i].n); if (memcmp(rb, d, ref[i].n)) { CHECK(!"what the Dreamcast reads is what it wrote"); } }
static void dc_op(void) {
    static int seed; int i = rand() % NF, w = rand() % 10; ops++; if (committing) busy_ops++;
    if (w < 5) { verify(i); return; }
    if (w == 5 && ref[i].there) { CHECK(f_unlink(ref[i].p) == FR_OK); ref[i].there = false; return; }
    uint32_t n = i % 3 == 0 ? 131072u : 1u + (uint32_t)rand() % 900u;
    if (v.nfree < n / 512 + 60) return;                 /* the real one waits for room: not in here */
    ref[i].seed = i % 3 == 0 && rand() % 3 ? ref[i].seed : ++seed;      /* often the same image again, as openMenu does */
    fill(ref[i].seed, n); FIL f; UINT wn = 0; FRESULT e = f_open(&f, ref[i].p, FA_WRITE | FA_CREATE_ALWAYS); CHECK(e == FR_OK); if (e) return;
    CHECK(f_write(&f, d, n, &wn) == FR_OK && wn == n); CHECK(f_close(&f) == FR_OK); ref[i].there = true; ref[i].n = n;
}
static void dc_turn(void) { if (!committing || depth || quiet) return; depth++; turns++; if (rand() % 25 == 0) dc_op(); depth--; }

int main(void) {
    memset(fl, 0xFF, sizeof fl); st.keep = SS_KEEP;
    ss_flash_t f = { NULL, fl_rd, fl_wr, fl_er, FLS, f_idle };
    CHECK(ss_mount(&st, &f) == SS_OK);
    vc_prov_t p = { NULL, p_list, p_read, p_store, p_remove, p_accept, f_idle };
    CHECK(vc_init(&v, &p, 1400)); CHECK(f_mount(&fs, "", 1) == FR_OK);
    CHECK(!f_mkdir("OPENMENU") && !f_mkdir("OPENMENU/SAVES"));
    for (int i = 0; i < NF; i++) { char q[64]; snprintf(q, sizeof q, "OPENMENU/SAVES/HDR-%04d", i / 3); if (i % 3 == 0) CHECK(!f_mkdir(q)); snprintf(ref[i].p, sizeof ref[i].p, "%s/%s", q, i % 3 == 0 ? "SLOT1.VMU" : i % 3 == 1 ? "TITLE.TXT" : "a long name.txt"); }
    uint32_t again = 0, done = 0;
    for (int seed = 1; seed <= 400; seed++) {
        srand((unsigned)seed);
        for (int k = rand() % 6; k >= 0; k--) dc_op();
        int r = commit();
        CHECK(r >= 0 || r == VC_AGAIN); if (r == VC_AGAIN) again++; else done++;
        if (seed % 20 == 0) {                            /* quiet: everything must get in, and only that */
            quiet = 1; r = commit(); quiet = 0;
            CHECK(r >= 0 && v.writes_since_commit == 0 && !v.refused);
            for (int i = 0; i < NF; i++) { char k[SS_KEY]; key_of(ref[i].p, k); uint32_t n = 0, ver; int g = ss_get(&st, k, 0, rb, sizeof rb, &n, NULL, NULL, &ver, NULL);
                CHECK((g == SS_OK) == ref[i].there); if (g == SS_OK && ref[i].there) { fill(ref[i].seed, ref[i].n); CHECK(n == ref[i].n && !memcmp(rb, d, n)); } }
            for (int i = 0; i < NF; i++) verify(i);
        }
        if (seed % 100 == 0) {                           /* the box starts again, the Dreamcast too */
            f_unmount(""); ss_free(&st); memset(&st, 0, sizeof st); st.keep = SS_KEEP; vc_free(&v); nfile = 0;
            CHECK(ss_mount(&st, &f) == SS_OK); CHECK(vc_init(&v, &p, 1400)); CHECK(f_mount(&fs, "", 1) == FR_OK);
            for (int i = 0; i < NF; i++) verify(i);
            f_mkdir("OPENMENU"); f_mkdir("OPENMENU/SAVES");        /* an empty folder is not kept: openMenu makes its folders each time (ensure_dirs) */
            for (int i = 0; i < NF; i += 3) { char q[64]; snprintf(q, sizeof q, "OPENMENU/SAVES/HDR-%04d", i / 3); f_mkdir(q); }
        }
    }
    CHECK(again > 20 && done > 20 && busy_ops > 200);
    printf("%u commits interrupted, %u whole; %u things done by the Dreamcast during one; at most %u ms of flash work without a chance to answer (%u s in all)\n", again, done, busy_ops, gap_max / 1000, (unsigned)(work_all / 1000000));
    CHECK(gap_max < 75000);
    /* a block that cannot be read is an error for the Dreamcast, never zeros */
    { int i = 0; while (!ref[i].there) i++; dead_block = true; FIL q; UINT r; if (!f_open(&q, ref[i].p, FA_READ)) { CHECK(f_read(&q, rb, 512, &r) != FR_OK); } CHECK(v.bad_reads > 0); dead_block = false; f_mount(&fs, "", 1); verify(i); }
    /* an empty file: not kept, and no fault that is tried again for ever */
    { FIL q; CHECK(!f_open(&q, "OPENMENU/EMPTY.TXT", FA_WRITE | FA_CREATE_ALWAYS)); f_close(&q); uint32_t rf = v.refused; CHECK(vc_commit(&v) >= 0 && v.refused == rf && !v.writes_since_commit); CHECK(!f_unlink("OPENMENU/EMPTY.TXT")); CHECK(vc_commit(&v) >= 0); }
    /* more files than the box keeps track of: nothing already kept is taken for deleted */
    { uint32_t rm = v.removed; int r = 0; for (int i = 0; i < 420 && r >= 0; i++) { char q[64]; snprintf(q, sizeof q, "OPENMENU/F%03d.TXT", i); FIL h; UINT w; if (f_open(&h, q, FA_WRITE | FA_CREATE_ALWAYS)) break; f_write(&h, "x", 1, &w); f_close(&h); if (i % 40 == 39) r = vc_commit(&v); }
      if (r != VC_FULL || v.removed != rm) printf("r %d removed %u/%u nodes %d refused %u\n", r, v.removed, rm, v.nnode, v.refused);
      CHECK(r == VC_FULL && v.removed == rm); for (int i = 0; i < NF; i++) verify(i); }
    printf(fails ? "vcard_live: %d failures\n" : "vcard_live: all ok (the card used during every flash erase; the store has what the Dreamcast wrote; restarts; unreadable blocks; empty files; too many files)\n", fails);
    return fails != 0;
}
