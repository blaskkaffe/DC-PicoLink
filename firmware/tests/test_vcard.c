/*
 * The virtual SD card (vcard_model.h) under a real FAT driver: ESP-IDF's FatFs mounts it as the
 * Dreamcast's KallistiOS would, reads what the provider has, and writes, renames and deletes as
 * openMenu does (OPENMENU/OPENMENU.CFG, LASTDISC.TXT, SAVES/<serial>/SLOTn.VMU of 128 KB, TITLE.TXT).
 * A commit must hand the provider exactly the openMenu files that changed (whole, in their latest
 * bytes), tell it what was deleted, ignore files outside OPENMENU, and leave the card as the
 * Dreamcast sees it; a rebuild (the Dreamcast starts the card again) lays it out anew.
 * Built by tools/run-tests.sh when IDF_PATH is set (it copies FatFs from ESP-IDF).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <stdbool.h>
#include "ff.h"
#include "diskio.h"
#include <malloc.h>
/* what the card takes of the box's PSRAM, and what happens when there is none */
static size_t mem_now, mem_peak, mem_limit = (size_t)-1;
static void *cnt_alloc(size_t n) {
    if (mem_now + n > mem_limit) return NULL;
    void *p = calloc(1, n);
    mem_now += malloc_usable_size(p); if (mem_now > mem_peak) mem_peak = mem_now;
    return p;
}
static void cnt_free(void *p) { if (p) { mem_now -= malloc_usable_size(p); free(p); } }
#define VC_ALLOC(n) cnt_alloc(n)
#define VC_FREE(p) cnt_free(p)
#define VC_FILEMAX (128u * 1024u)                        /* as vcard.c */
#include "../vcard_model.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

/* ---- the provider: files in RAM, openMenu's folder only; a VMU image comes back with blocks 200-240 blank ---- */
#define PF 300
static struct { char path[VC_PATH]; uint8_t *d; uint32_t n; bool live; } pf[PF];
static int npf; static uint32_t stores, removes;
static int pf_find(const char *p) { for (int i = 0; i < npf; i++) if (pf[i].live && !strcasecmp(pf[i].path, p)) return i; return -1; }
static void pf_put(const char *p, const uint8_t *d, uint32_t n) {
    int i = pf_find(p);
    if (i < 0) { i = npf++; snprintf(pf[i].path, sizeof pf[i].path, "%s", p); }
    free(pf[i].d); pf[i].d = malloc(n ? n : 1); memcpy(pf[i].d, d, n); pf[i].n = n; pf[i].live = true;
    size_t l = strlen(p);
    if (n == 131072 && l > 4 && !strcasecmp(p + l - 4, ".VMU")) memset(pf[i].d + 200 * 512, 0, 41 * 512);   /* stored as the box does */
}
static bool p_list(void *c, int i, char *path, size_t cap, uint32_t *size, uint32_t *id) {
    (void)c;
    for (int k = 0, seen = 0; k < npf; k++) if (pf[k].live) { if (seen++ == i) { snprintf(path, cap, "%s", pf[k].path); *size = pf[k].n; *id = (uint32_t)k; return true; } }
    return false;
}
static bool p_read(void *c, uint32_t id, uint32_t off, uint8_t *b, uint32_t n) { (void)c; if (id >= (uint32_t)npf || off + n > pf[id].n) return false; memcpy(b, pf[id].d + off, n); return true; }
static bool p_store(void *c, const char *path, const uint8_t *d, uint32_t n, uint32_t *id, uint32_t *sz) { (void)c; pf_put(path, d, n); *id = (uint32_t)pf_find(path); *sz = n; stores++; return true; }
static bool p_remove(void *c, const char *path) { (void)c; int i = pf_find(path); if (i < 0) return false; pf[i].live = false; removes++; return true; }
static bool p_accept(void *c, const char *path) { (void)c; return !strncasecmp(path, "OPENMENU/", 9); }

static vc_t v;
static uint32_t write_fails;

/* ---- FatFs's disk: the virtual card; a full overlay commits first, as the box will ---- */
DSTATUS disk_status(BYTE pd) { (void)pd; return 0; }
DSTATUS disk_initialize(BYTE pd) { (void)pd; return 0; }
DRESULT disk_read(BYTE pd, BYTE *buf, LBA_t lba, UINT count) { (void)pd; for (UINT i = 0; i < count; i++) if (!vc_read(&v, (uint32_t)lba + i, buf + 512u * i)) return RES_ERROR; return RES_OK; }
DRESULT disk_write(BYTE pd, const BYTE *buf, LBA_t lba, UINT count) {
    (void)pd;
    for (UINT i = 0; i < count; i++) {
        if (vc_write(&v, (uint32_t)lba + i, buf + 512u * i)) continue;
        vc_commit(&v);
        if (!vc_write(&v, (uint32_t)lba + i, buf + 512u * i)) { write_fails++; return RES_ERROR; }
    }
    return RES_OK;
}
DRESULT disk_ioctl(BYTE pd, BYTE cmd, void *b) {
    (void)pd;
    switch (cmd) {
    case CTRL_SYNC: return RES_OK;
    case GET_SECTOR_COUNT: *(LBA_t *)b = VC_BLOCKS; return RES_OK;
    case GET_SECTOR_SIZE: *(WORD *)b = 512; return RES_OK;
    case GET_BLOCK_SIZE: *(DWORD *)b = 1; return RES_OK;
    default: return RES_PARERR;
    }
}
const PARTITION VolToPart[FF_VOLUMES] = { { 0, 0 }, { 1, 0 } };
DWORD get_fattime(void) { return ((DWORD)(2026 - 1980) << 25) | (12u << 21) | (14u << 16); }
void *ff_memalloc(UINT n) { return malloc(n); }
void ff_memfree(void *p) { free(p); }

static FATFS fs;
static uint8_t big[131072], rb[131072];
static void pattern(uint8_t *d, uint32_t n, int seed) { for (uint32_t i = 0; i < n; i++) d[i] = (uint8_t)(i * 31 + seed * 7 + (i >> 9)); }
static bool put_file(const char *p, const uint8_t *d, uint32_t n) {
    FIL f; UINT w = 0;
    if (f_open(&f, p, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
    bool ok = f_write(&f, d, n, &w) == FR_OK && w == n;
    return f_close(&f) == FR_OK && ok;
}
static long get_file(const char *p, uint8_t *d, uint32_t cap) {
    FIL f; UINT r = 0;
    if (f_open(&f, p, FA_READ) != FR_OK) return -1;
    FRESULT e = f_read(&f, d, cap, &r);
    f_close(&f);
    return e == FR_OK ? (long)r : -1;
}
static bool remount(void) { f_unmount(""); return f_mount(&fs, "", 1) == FR_OK; }
static bool same_as_provider(const char *fat_path, const char *pf_path) {
    int i = pf_find(pf_path);
    long n = get_file(fat_path, rb, sizeof rb);
    return i >= 0 && n == (long)pf[i].n && !memcmp(rb, pf[i].d, (size_t)n);
}

int main(void) {
    /* what the box has: openMenu's settings and two games' backups */
    uint8_t cfg[300]; pattern(cfg, sizeof cfg, 1);
    pf_put("OPENMENU/OPENMENU.CFG", cfg, sizeof cfg);
    pattern(big, sizeof big, 2); pf_put("OPENMENU/SAVES/HDR-0001/SLOT1.VMU", big, sizeof big);
    pf_put("OPENMENU/SAVES/HDR-0001/TITLE.TXT", (const uint8_t *)"Quake III Arena", 15);
    pattern(big, sizeof big, 3); pf_put("OPENMENU/SAVES/T-8101N/SLOT1.VMU", big, sizeof big);
    pf_put("OPENMENU/SAVES/T-8101N/TITLE.TXT", (const uint8_t *)"Alien Front Online", 18);
    vc_prov_t p = { NULL, p_list, p_read, p_store, p_remove, p_accept };
    CHECK(vc_init(&v, &p, 512));

    /* mounted as the Dreamcast does: every file reads as the provider has it */
    CHECK(f_mount(&fs, "", 1) == FR_OK);
    CHECK(same_as_provider("OPENMENU/OPENMENU.CFG", "OPENMENU/OPENMENU.CFG"));
    CHECK(same_as_provider("OPENMENU/SAVES/HDR-0001/SLOT1.VMU", "OPENMENU/SAVES/HDR-0001/SLOT1.VMU"));
    CHECK(same_as_provider("OPENMENU/SAVES/T-8101N/TITLE.TXT", "OPENMENU/SAVES/T-8101N/TITLE.TXT"));
    DWORD fre = 0; FATFS *pfs; CHECK(f_getfree("", &fre, &pfs) == FR_OK && fre > 15000);

    /* openMenu's backup after a game, its settings, LASTDISC; a file outside OPENMENU; a delete */
    pattern(big, sizeof big, 4);
    CHECK(f_mkdir("OPENMENU/SAVES/MK-51000") == FR_OK);
    CHECK(put_file("OPENMENU/SAVES/MK-51000/SLOT1.VMU", big, sizeof big));
    CHECK(put_file("OPENMENU/SAVES/MK-51000/TITLE.TXT", (const uint8_t *)"Soul Calibur", 12));
    pattern(cfg, sizeof cfg, 5); CHECK(put_file("OPENMENU/OPENMENU.CFG", cfg, sizeof cfg));
    CHECK(put_file("OPENMENU/LASTDISC.TXT", (const uint8_t *)"MK-51000 1", 10));
    CHECK(f_mkdir("OTHER") == FR_OK && put_file("OTHER/README.TXT", (const uint8_t *)"not openMenu", 12));
    CHECK(f_unlink("OPENMENU/SAVES/T-8101N/TITLE.TXT") == FR_OK);
    uint8_t lower[64]; pattern(lower, sizeof lower, 6);
    CHECK(put_file("OPENMENU/SAVES/MK-51000/Slot2 label.txt", lower, sizeof lower));   /* a long, mixed-case name */
    uint32_t s0 = stores, r0 = removes;
    int ch = vc_commit(&v);
    CHECK(ch == 6 && stores - s0 == 5 && removes - r0 == 1);
    CHECK(pf_find("OPENMENU/SAVES/MK-51000/SLOT1.VMU") >= 0 && pf_find("OPENMENU/LASTDISC.TXT") >= 0);
    CHECK(pf_find("OPENMENU/SAVES/MK-51000/Slot2 label.txt") >= 0);
    CHECK(pf_find("OTHER/README.TXT") < 0 && pf_find("OPENMENU/SAVES/T-8101N/TITLE.TXT") < 0);
    { int i = pf_find("OPENMENU/OPENMENU.CFG"); CHECK(i >= 0 && pf[i].n == sizeof cfg && !memcmp(pf[i].d, cfg, sizeof cfg)); }
    { int i = pf_find("OPENMENU/SAVES/MK-51000/SLOT1.VMU");     /* the provider's own form: the hidden blocks blank */
      CHECK(i >= 0 && pf[i].n == 131072 && !memcmp(pf[i].d, big, 200 * 512) && !memcmp(pf[i].d + 241 * 512, big + 241 * 512, 15 * 512)); }
    printf("after the first commit: %u blocks still held for the Dreamcast\n", v.ovn);
    CHECK(v.ovn < 64);                                  /* the data blocks went to the provider */

    /* still mounted (KallistiOS keeps its view): the card stays as it saw it */
    CHECK(get_file("OTHER/README.TXT", rb, sizeof rb) == 12 && !memcmp(rb, "not openMenu", 12));
    CHECK(remount());
    CHECK(same_as_provider("OPENMENU/SAVES/MK-51000/SLOT1.VMU", "OPENMENU/SAVES/MK-51000/SLOT1.VMU"));
    CHECK(same_as_provider("OPENMENU/OPENMENU.CFG", "OPENMENU/OPENMENU.CFG"));
    CHECK(get_file("OPENMENU/SAVES/T-8101N/TITLE.TXT", rb, sizeof rb) < 0);

    /* more writes after the commit, the same file again, and a commit with nothing new */
    CHECK(put_file("OPENMENU/LASTDISC.TXT", (const uint8_t *)"HDR-0001 1", 10));
    pattern(big, sizeof big, 7); CHECK(put_file("OPENMENU/SAVES/HDR-0001/SLOT1.VMU", big, sizeof big));
    s0 = stores;
    CHECK(vc_commit(&v) == 2 && stores - s0 == 2);
    CHECK(vc_commit(&v) == 0);
    { int i = pf_find("OPENMENU/LASTDISC.TXT"); CHECK(i >= 0 && pf[i].n == 10 && !memcmp(pf[i].d, "HDR-0001 1", 10)); }

    /* the Dreamcast starts the card again: laid out anew; openMenu's files are there, OTHER is gone */
    vc_rebuild(&v);
    CHECK(remount());
    CHECK(v.ovn == 0);
    CHECK(same_as_provider("OPENMENU/SAVES/HDR-0001/SLOT1.VMU", "OPENMENU/SAVES/HDR-0001/SLOT1.VMU"));
    CHECK(same_as_provider("OPENMENU/SAVES/MK-51000/Slot2 label.txt", "OPENMENU/SAVES/MK-51000/Slot2 label.txt"));
    CHECK(same_as_provider("OPENMENU/LASTDISC.TXT", "OPENMENU/LASTDISC.TXT"));
    CHECK(get_file("OTHER/README.TXT", rb, sizeof rb) < 0);
    { FF_DIR d; FILINFO fi; int n = 0; CHECK(f_opendir(&d, "OPENMENU/SAVES") == FR_OK); while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) n++; f_closedir(&d); CHECK(n == 3); }

    /* many games (more than one cluster of entries, long names), each with an image: laid out and read back */
    for (int g = 0; g < 150; g++) {
        char path[VC_PATH];
        snprintf(path, sizeof path, "OPENMENU/SAVES/Game number %03d/SLOT1.VMU", g);
        pattern(big, 4096, 100 + g); pf_put(path, big, 4096);
    }
    vc_rebuild(&v);
    CHECK(remount());
    int ok = 0;
    for (int g = 0; g < 150; g++) {
        char path[VC_PATH]; snprintf(path, sizeof path, "OPENMENU/SAVES/Game number %03d/SLOT1.VMU", g);
        ok += same_as_provider(path, path);
    }
    CHECK(ok == 150);

    /* more written than the overlay holds at once (512 blocks): commits on the way, nothing lost */
    for (int g = 0; g < 6; g++) {
        char path[VC_PATH]; snprintf(path, sizeof path, "OPENMENU/SAVES/Game number %03d/SLOT2.VMU", g);
        pattern(big, sizeof big, 300 + g); CHECK(put_file(path, big, sizeof big));
    }
    vc_commit(&v);
    CHECK(write_fails == 0);
    int got = 0;
    for (int g = 0; g < 6; g++) {
        char path[VC_PATH]; snprintf(path, sizeof path, "OPENMENU/SAVES/Game number %03d/SLOT2.VMU", g);
        int i = pf_find(path); pattern(big, sizeof big, 300 + g);
        got += i >= 0 && pf[i].n == 131072 && !memcmp(pf[i].d, big, 200 * 512);
    }
    CHECK(got == 6);
    CHECK(remount());
    { int i = pf_find("OPENMENU/SAVES/Game number 005/SLOT2.VMU"); long n = get_file("OPENMENU/SAVES/Game number 005/SLOT2.VMU", rb, sizeof rb);
      CHECK(i >= 0 && n == 131072 && !memcmp(rb, pf[i].d, 131072)); }

    /* memory: with an image written and being kept, at most 480 KB (vcard.c's own tables come on top: 90 KB; the box has
       about 780 KB with the 512 KB traffic log). Without memory for the image a commit fails, forgets nothing, and
       the next one keeps it (2026-12-23: 256 KB was taken for every commit, more than the box had) */
    pattern(big, sizeof big, 777);
    vc_commit(&v); mem_peak = mem_now;
    CHECK(mem_now < 200 * 1024);
    CHECK(put_file("OPENMENU/SAVES/Game number 001/SLOT3.VMU", big, sizeof big));
    uint32_t s1 = stores;
    mem_limit = mem_now + 150 * 1024;
    CHECK(vc_commit(&v) == -1 && v.filebuf == NULL);
    { long n = get_file("OPENMENU/SAVES/Game number 001/SLOT3.VMU", rb, sizeof rb); CHECK(n == 131072 && !memcmp(rb, big, 131072)); }
    mem_limit = (size_t)-1;
    CHECK(vc_commit(&v) > 0 && stores > s1);
    CHECK(mem_peak < 480 * 1024);
    { int i = pf_find("OPENMENU/SAVES/Game number 001/SLOT3.VMU"); CHECK(i >= 0 && pf[i].n == 131072 && !memcmp(pf[i].d, big, 200 * 512)); }
    size_t pk = mem_peak;
    vc_free(&v); CHECK(mem_now == 0);                     /* nothing left behind */
    printf("  most memory while keeping an image: %zu KB\n", pk / 1024);

    printf(fails ? "vcard: %d failures\n" : "vcard: all ok (FatFs mounts the made-up card; openMenu's writes, deletes and long names reach the provider; other folders stay out; rebuilt and read back; 150 games; more than the overlay holds)\n", fails);
    return fails != 0;
}
