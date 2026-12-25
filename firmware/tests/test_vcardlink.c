/*
 * The virtual SD card end to end: FatFs (as the Dreamcast's file system) -> the SD emulation's shared state
 * (sd_model.h: read slots, write ring) -> the cable's source -> a link with delay that loses packets -> the
 * box's side -> vcard_model.h. openMenu's Serial VMU does what it does (serial_vmu.c): back up a VMU image,
 * TITLE, LASTDISC, restore it. No block may take longer than KallistiOS waits for it. The box going
 * silent takes the card out and lets a waiting write go. Built by run-tests.sh when IDF_PATH is set.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "ff.h"
#include "diskio.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
/* sd_model.h's byte side is not used here: the test plays core1 */
#define SD_PUSH(b) ((void)(b))
#define SD_DMA(b, l) ((void)(b), (void)(l))
#define SD_DMA_BUSY() false
#define SD_FLUSH() ((void)0)
#define SD_FILL(v) ((void)(v))
#define HOST_WRITE(p, n) ((void)(p), (uint32_t)(n))
#define HOST_WRITE_AVAIL() 0u
#include "../sd_model.h"
sd_shared_t sd;
#include "../vcard_model.h"

static uint32_t now; static int loss; static uint32_t lost, box_dead;
typedef struct { uint32_t at; size_t n; uint8_t d[600]; } pkt_t;
#define Q 64
static pkt_t qa[Q], qb[Q]; static int na, nb;          /* a: to the box, b: to the cable */
static bool put(pkt_t *q, int *n, const void *p, size_t l) {
    if (*n == Q || l > 600) return false;
    if (loss && rand() % 1000 < loss) { lost++; return true; }
    uint32_t t = now + 300 + (uint32_t)l / 2; if (*n && (int32_t)(q[*n - 1].at - t) > 0) t = q[*n - 1].at;
    q[*n].at = t; q[*n].n = l; memcpy(q[*n].d, p, l); (*n)++; return true;
}
#define VCL_SEND(p, n) put(qa, &na, (p), (n))
#define VCL_REPLY(p, n) put(qb, &nb, (p), (n))
#include "../vcardlink_model.h"

static struct { char path[VC_PATH]; uint8_t *d; uint32_t n; bool live; } pf[64]; static int npf;
static int find(const char *p) { for (int i = 0; i < npf; i++) if (pf[i].live && !strcasecmp(pf[i].path, p)) return i; return -1; }
static bool p_list(void *c, int i, char *o, size_t cap, uint32_t *s, uint32_t *id) { (void)c; for (int k = 0, m = 0; k < npf; k++) if (pf[k].live && m++ == i) { snprintf(o, cap, "%s", pf[k].path); *s = pf[k].n; *id = (uint32_t)k; return true; } return false; }
static bool p_read(void *c, uint32_t id, uint32_t off, uint8_t *b, uint32_t n) { (void)c; memcpy(b, pf[id].d + off, n); return true; }
static bool p_store(void *c, const char *p, const uint8_t *d, uint32_t n, uint32_t *id, uint32_t *so) {
    (void)c; int i = find(p); if (i < 0) { i = npf++; snprintf(pf[i].path, sizeof pf[i].path, "%s", p); }
    free(pf[i].d); pf[i].d = malloc(n + 1); memcpy(pf[i].d, d, n); pf[i].n = n; pf[i].live = true; *id = (uint32_t)i; *so = n; return true; }
static bool p_remove(void *c, const char *p) { (void)c; int i = find(p); if (i < 0) return false; pf[i].live = false; return true; }
static bool p_accept(void *c, const char *p) { (void)c; return !strncasecmp(p, "OPENMENU/", 9); }

static vc_t v; static vcl_cable_t cab; static uint32_t t_off;
static void step(void) {
    now += 20;
    if (!box_dead && now - t_off > VCL_OFFER_US) { uint8_t m[6] = { 'V', 1 }; vcl__p32(m + 2, VC_BLOCKS); put(qb, &nb, m, 6); t_off = now; }
    while (na && (int32_t)(now - qa[0].at) >= 0) {
        pkt_t k = qa[0]; memmove(qa, qa + 1, sizeof(pkt_t) * (size_t)--na);
        if (!box_dead && vcl_box_rx(&v, k.d, k.n) == -2) vc_commit(&v);
    }
    while (nb && (int32_t)(now - qb[0].at) >= 0) { pkt_t k = qb[0]; memmove(qb, qb + 1, sizeof(pkt_t) * (size_t)--nb); vcl_cable_rx(&cab, k.d, k.n, now); }
    if (cab.offered && !cab.on) vcl_attach(&cab);
    vcl_cable_poll(&cab, now);
}
static uint32_t rd_max, wr_max;
/* core1's part: publish a read run, take each slot when it is ready; a block comes over SPI in ~400 us */
DRESULT disk_read(BYTE pd, BYTE *b, LBA_t lba, UINT cnt) {
    (void)pd;
    sd.rd_start = (uint32_t)lba; sd.rd_count = cnt == 1 ? 1 : 0xFFFFFFFFu; sd.rd_consumed = 0; __sync_synchronize(); sd.rd_gen++;
    for (UINT i = 0; i < cnt; i++) {
        uint32_t t0 = now;
        while ((sd.rd_ready >> 16) != (sd.rd_gen & 0xFFFF) || (sd.rd_ready & 0xFFFF) <= i) { step(); if (now - t0 > 1000000u || !sd.present) return RES_ERROR; }
        if (now - t0 > rd_max) rd_max = now - t0;
        const uint8_t *s = &sd.slot[i % SD_SLOTS][SD_SLOT_HDR];
        if (sd_crc16(s, 512) != (uint16_t)(s[512] << 8 | s[513])) return RES_ERROR;
        for (int k = 0; k < 20; k++) step();
        memcpy(b + 512 * i, s, 512);
        sd.rd_consumed = i + 1;
    }
    sd.rd_count = 0; sd.rd_gen++;
    return RES_OK;
}
DRESULT disk_write(BYTE pd, const BYTE *b, LBA_t lba, UINT cnt) {
    (void)pd;
    for (UINT i = 0; i < cnt; i++) {
        uint32_t t0 = now;
        while (!sd_wr_room()) { step(); if (now - t0 > 1000000u) return RES_ERROR; }
        uint32_t s = sd.wr_seq + 1;
        memcpy(sd_wr_data(s), b + 512 * i, 512); sd.wr_lbas[(s - 1) % SD_WR_SLOTS] = (uint32_t)lba + i; sd.wr_seq = s;
        for (int k = 0; k < 20; k++) step();
        if (now - t0 > wr_max) wr_max = now - t0;
    }
    uint32_t t0 = now;
    while (sd.wr_ack != sd.wr_seq) { step(); if (now - t0 > 5000000u) return RES_ERROR; }
    if (now - t0 > wr_max) wr_max = now - t0;
    return sd.present ? RES_OK : RES_ERROR;
}
DSTATUS disk_status(BYTE p) { (void)p; return 0; }
DSTATUS disk_initialize(BYTE p) { (void)p; return 0; }
DRESULT disk_ioctl(BYTE p, BYTE c, void *b) { (void)p; if (c == GET_SECTOR_COUNT) *(LBA_t *)b = sd.blocks; else if (c == GET_SECTOR_SIZE) *(WORD *)b = 512; else if (c == GET_BLOCK_SIZE) *(DWORD *)b = 1; return RES_OK; }
const PARTITION VolToPart[FF_VOLUMES] = { { 0, 0 }, { 1, 0 } };
DWORD get_fattime(void) { return 0x5D960000u; }
void *ff_memalloc(UINT n) { return malloc(n); }
void ff_memfree(void *p) { free(p); }

static uint8_t img[131072], rb[131072];
static void pat(int s) { for (uint32_t i = 0; i < sizeof img; i++) img[i] = (uint8_t)(i * 13 + (i >> 9) * 7 + (uint32_t)s); }
static bool wr(const char *p, const void *d, UINT n) { FIL f; UINT w = 0; if (f_open(&f, p, FA_WRITE | FA_CREATE_ALWAYS)) return false; bool ok = !f_write(&f, d, n, &w) && w == n; return !f_close(&f) && ok; }
static bool rd(const char *p, const void *d, UINT n) { FIL f; UINT r = 0; if (f_open(&f, p, FA_READ)) return false; bool ok = !f_read(&f, rb, sizeof rb, &r) && r == n && !memcmp(rb, d, n); f_close(&f); return ok; }

int main(void) {
    vc_prov_t p = { 0, p_list, p_read, p_store, p_remove, p_accept };
    now = 0xFFF00000u;                                 /* the 71.6-minute clock wraps during the test */
    t_off = now;
    CHECK(vc_init(&v, &p, 352));
    CHECK(!sd.present);
    for (int i = 0; i < 100000 && !sd.present; i++) step();
    CHECK(sd.present && sd.blocks == (VC_BLOCKS & ~1023u));
    static FATFS fs;
    for (int round = 0; round < 3; round++) {
        loss = round * 10;                             /* 0, 1 %, 2 % of the packets lost */
        rd_max = wr_max = 0;
        CHECK(f_mount(&fs, "", 1) == FR_OK);
        for (int g = 0; g < 6; g++) {                  /* openMenu: folders, image, title, LASTDISC; more than the overlay holds in all */
            char q[80]; pat(round * 50 + g);
            FRESULT r = f_mkdir("OPENMENU"); CHECK(r == FR_OK || r == FR_EXIST);
            r = f_mkdir("OPENMENU/SAVES"); CHECK(r == FR_OK || r == FR_EXIST);
            snprintf(q, sizeof q, "OPENMENU/SAVES/HDR-%04d", g); r = f_mkdir(q); CHECK(r == FR_OK || r == FR_EXIST);
            snprintf(q, sizeof q, "OPENMENU/SAVES/HDR-%04d/SLOT1.VMU", g); CHECK(wr(q, img, sizeof img));
            snprintf(q, sizeof q, "OPENMENU/SAVES/HDR-%04d/TITLE.TXT", g); CHECK(wr(q, "Game", 4));
            CHECK(wr("OPENMENU/LASTDISC.TXT", "HDR-0001-1", 10));
            if (g & 1) vc_commit(&v);                  /* the box: a pause in the Dreamcast's use */
        }
        CHECK(f_unlink("OPENMENU/LASTDISC.TXT") == FR_OK);
        vc_commit(&v);
        CHECK(find("OPENMENU/LASTDISC.TXT") < 0);
        f_unmount(""); CHECK(f_mount(&fs, "", 1) == FR_OK);
        for (int g = 0; g < 6; g++) {
            char q[80]; pat(round * 50 + g); snprintf(q, sizeof q, "OPENMENU/SAVES/HDR-%04d/SLOT1.VMU", g);
            int i = find(q); CHECK(i >= 0 && pf[i].n == sizeof img && !memcmp(pf[i].d, img, sizeof img));
            CHECK(rd(q, img, sizeof img));
        }
        printf("loss %d.%d %%: longest wait for a block %u us, for a write %u us; %u requests repeated\n", loss / 10, loss % 10, rd_max, wr_max, cab.again);
        CHECK(rd_max < 50000 && wr_max < 400000);
        if (round == 0) { uint32_t h = v.ovn; sd.starts++; for (int i = 0; i < 5000; i++) step(); CHECK(h <= VCL_FRESH_AT || !v.ovn); }   /* the next start of the Dreamcast */
        if (round == 1) { vc_rebuild(&v); }            /* the box restarted between two starts of the Dreamcast */
    }
    CHECK(lost > 20);
    /* the box started again: another card (its files lie elsewhere), so this one is taken out; the same id changes nothing */
    { uint8_t m[10] = { 'V', 1 }; vcl__p32(m + 2, VC_BLOCKS); m[6] = 7; vcl_cable_rx(&cab, m, 10, now); CHECK(!cab.on && !sd.present); vcl_attach(&cab); vcl_cable_rx(&cab, m, 10, now); CHECK(cab.on && sd.present); m[6] = 0; vcl_cable_rx(&cab, m, 10, now); vcl_attach(&cab); }
    /* the box goes silent in the middle of a write: the Dreamcast is let go, the card is out; back: in again */
    loss = 0; box_dead = 1; na = 0;
    uint32_t t0 = now;
    CHECK(disk_write(0, img, 5000, 1) == RES_ERROR && now - t0 < 5000000u && !sd.present);
    box_dead = 0;
    for (int i = 0; i < 100000 && !sd.present; i++) step();
    CHECK(sd.present);
    CHECK(f_mount(&fs, "", 1) == FR_OK && rd("OPENMENU/SAVES/HDR-0000/TITLE.TXT", "Game", 4));
    printf(fails ? "vcardlink: %d failures\n" : "vcardlink: all ok (openMenu's backup and restore through the cable's buffers and a link that loses up to 2 %%; the box silent: card out, no hang)\n", fails);
    return fails != 0;
}
