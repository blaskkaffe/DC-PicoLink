/* Host test, end to end: KallistiOS sd.c (as in test_sd.c) against the cable's card side
   (sd_model.h, with the PIO timing), fed by the slot card source (sdcard_model.h) on a
   simulated real card (as in test_sdcard.c). A FAT-like job: runs of blocks written with
   CMD25 and CMD24 between them, read back with CMD18/CMD17 right after, then again. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <assert.h>
#include <stdbool.h>
#include <unistd.h>

/* ---- simulated PIO TX path ---- */
static uint8_t fifo[4]; static int fn;
static const uint8_t *dma_p; static int dma_n;
static uint8_t fill = 0xFF;
static void dma_refill(void) { while (fn < 4 && dma_n > 0) { fifo[fn++] = *dma_p++; dma_n--; } }
#define SD_PUSH(b)      do { assert(dma_n == 0 && fn < 4); fifo[fn++] = (b); } while (0)
#define SD_DMA(buf,len) do { assert(dma_n == 0); dma_p = (buf); dma_n = (len); dma_refill(); } while (0)
#define SD_DMA_BUSY()   (dma_n > 0)
#define SD_FLUSH()      do { fn = 0; dma_n = 0; } while (0)
#define SD_FILL(v)      (fill = (v))


#define HOST_WRITE(p, n) false
#define HOST_WRITE_AVAIL() 0u
static uint32_t clock_us;                 /* 1 us per Dreamcast byte; the slot card costs nothing */
static long bytes_clocked;
#define SD_NOW_US() (clock_us)
#include "../sd_model.h"
sd_shared_t sd; sd_card_t sdc; sd_host_t sdh;
static int real_fd = -1;

/* ---- the simulated card ---- */
#define PBLK 4096u
static uint8_t pimg[PBLK][512];
static struct {
    bool inserted, sdhc, v2, selected, app;
    int idle_left;             /* ACMD41 answers "busy" this many times */
    uint8_t cmd[6]; int cn;
    uint8_t out[700]; int on, op;
    int wr_state, wr_n; uint32_t wr_lba; uint8_t wr[512];
    int busy;                  /* bytes of busy after a write (kept across deselect) */
    int slow;                  /* the next write programs this long instead (bytes) */
    int latency;               /* 0xFF bytes before a data token */
    int fail_reads;            /* the next N block reads answer an error */
    int corrupt;               /* the next N blocks sent have one bit flipped (a glitch on the wires) */
    bool streaming; uint32_t st_blk;   /* CMD18 */
    bool multi;                        /* CMD25: blocks with 0xFC until the 0xFD stop token */
    uint32_t cmds, cmd17, cmd18, cmd12, cmd24, cmd25, stops;
} card;

static void out_push(uint8_t b) { card.out[card.on++] = b; }
static void out_ffs(int n) { while (n--) out_push(0xFF); }

static void block_out(uint32_t b) {
    out_ffs(card.latency); out_push(0xFE);
    int at = card.on;
    for (int i = 0; i < 512; i++) out_push(pimg[b][i]);
    uint16_t crc = sd_crc16(pimg[b], 512);
    out_push((uint8_t)(crc >> 8)); out_push((uint8_t)crc);
    if (card.corrupt) { card.corrupt--; card.out[at + 100] ^= 0x10; }
}
static uint32_t addr_blk(uint32_t a) { return card.sdhc ? a : a / 512; }

static void exec(void) {
    uint8_t c = card.cmd[0] & 0x3F;
    uint32_t a = (uint32_t)card.cmd[1] << 24 | (uint32_t)card.cmd[2] << 16 | (uint32_t)card.cmd[3] << 8 | card.cmd[4];
    card.cmds++;
    card.on = card.op = 0;
    out_push(0xFF);                                   /* Ncr = 1 */
    bool app = card.app; card.app = false;
    if (c == 0) { out_push(0x01); card.idle_left = 3; return; }
    if (c == 8) { if (!card.v2) { out_push(0x05); return; } out_push(0x01); out_push(0); out_push(0); out_push(0x01); out_push(0xAA); return; }
    if (c == 55) { card.app = true; out_push(card.idle_left ? 0x01 : 0x00); return; }
    if (c == 41 && app) { if (card.idle_left) { card.idle_left--; out_push(0x01); } else out_push(0x00); return; }
    if (c == 58) { out_push(0x00); out_push(card.sdhc ? 0xC0 : 0x80); out_push(0xFF); out_push(0x80); out_push(0x00); return; }
    if (c == 16) { out_push(card.sdhc ? 0x04 : 0x00); return; }
    if (c == 9) {
        uint8_t csd[16] = { 0 };
        if (card.sdhc) { csd[0] = 0x40; uint32_t cs = PBLK / 1024 - 1; csd[7] = (uint8_t)(cs >> 16); csd[8] = (uint8_t)(cs >> 8); csd[9] = (uint8_t)cs; }
        else {                                        /* 2 MiB: READ_BL_LEN 9, C_SIZE_MULT 7, C_SIZE 7 */
            csd[0] = 0x00; csd[5] = 0x09; uint32_t cs = 7; csd[6] = (uint8_t)(cs >> 10); csd[7] = (uint8_t)(cs >> 2); csd[8] = (uint8_t)(cs << 6);
            csd[9] = 0x03; csd[10] = 0x80;
        }
        out_push(0x00); out_ffs(2); out_push(0xFE);
        for (int i = 0; i < 16; i++) out_push(csd[i]);
        out_push(0); out_push(0);
        return;
    }
    if (c == 12) { card.cmd12++; card.streaming = false; out_push(0x00); out_push(0x00); out_push(0x00); return; }   /* R1, then 2 busy */
    if (card.streaming) { out_push(0x04); return; }   /* only CMD12 during a stream */
    if (c == 17 || c == 18) {
        uint32_t b = addr_blk(a);
        if (b >= PBLK) { out_push(0x40); return; }
        if (card.fail_reads) { card.fail_reads--; out_push(0x08); return; }      /* CRC/communication error */
        out_push(0x00);
        if (c == 18) { card.cmd18++; card.streaming = true; card.st_blk = b; return; }   /* blocks follow in xfer() */
        card.cmd17++;
        block_out(b);
        return;
    }
    if (c == 24) {
        uint32_t b = addr_blk(a);
        if (b >= PBLK) { out_push(0x40); return; }
        card.cmd24++;
        out_push(0x00); card.wr_state = 1; card.wr_lba = b; card.multi = false; return;
    }
    if (c == 25) {
        uint32_t b = addr_blk(a);
        if (b >= PBLK) { out_push(0x40); return; }
        card.cmd25++;
        out_push(0x00); card.wr_state = 1; card.wr_lba = b; card.multi = true; return;
    }
    out_push(0x04);                                   /* illegal command */
}

static uint8_t xfer(uint8_t mosi) {
    clock_us += 1;
    if (!card.inserted || !card.selected) return 0xFF;
    if (card.wr_state == 1) {
        if (card.op < card.on) return card.out[card.op++];
        if (card.busy) { card.busy--; return 0x00; }                 /* the last block of a CMD25 programming */
        if (mosi == (card.multi ? 0xFC : 0xFE)) { card.wr_state = 2; card.wr_n = 0; }
        else if (card.multi && mosi == 0xFD) { card.wr_state = 0; card.multi = false; card.stops++; card.busy = 50; }
        return 0xFF;
    }
    if (card.wr_state == 2) {
        if (card.wr_n < 512) card.wr[card.wr_n] = mosi;
        if (++card.wr_n == 514) {
            memcpy(pimg[card.wr_lba], card.wr, 512);
            card.wr_state = 3;
        }
        return 0xFF;
    }
    if (card.wr_state == 3) { card.wr_state = card.multi ? 1 : 0; card.busy = card.slow ? card.slow : 300; card.slow = 0; if (card.multi && card.wr_lba < PBLK - 1) card.wr_lba++; return 0xE5; }   /* xxx0 0101 accepted */
    if (card.busy) { card.busy--; return 0x00; }
    if (card.streaming && card.op >= card.on && card.st_blk < PBLK) { card.on = card.op = 0; block_out(card.st_blk++); }   /* the next block of the stream */
    uint8_t miso = card.op < card.on ? card.out[card.op++] : 0xFF;
    if (card.cn == 0 && (mosi & 0xC0) == 0x40) card.cmd[card.cn++] = mosi;
    else if (card.cn) { card.cmd[card.cn++] = mosi; if (card.cn == 6) { card.cn = 0; exec(); } }
    return miso;
}


static int speed;
#define SDL_XFER(b) xfer(b)
#define SDL_CS(on) (card.selected = (on), card.cn = card.selected ? card.cn : 0)
#define SDL_SLOW() (speed = 1)
#define SDL_FAST() (speed = 2)
#define SDL_NOW_US() (clock_us)
#include "../sdcard_model.h"
static sdl_card_t c; static sdl_src_t src;
static int core0_every = 1;               /* slot card polls per Dreamcast byte (1 = as often as bytes) */
static int c0n;
static void core0(void) {
    clock_us++;
    if (++c0n < core0_every) return;
    c0n = 0;
    if (!sdl_src_poll(&src, &c, 2)) { printf("the slot card counted as gone at %u us: errors %u, crc %u, last_r1 %02X, cmd17 %u cmd18 %u cmd24 %u cmd25 %u, busy %d\n", clock_us, c.errors, c.crc_bad, c.last_r1, card.cmd17, card.cmd18, card.cmd24, card.cmd25, card.busy); exit(1); }
}
/* ---- the SPI wire ---- */
static bool cs;
static uint8_t osr = 0xFF;                /* MISO byte for the current slot */
#include <time.h>
static uint8_t spi_rw_byte(uint8_t mosi) {
    bytes_clocked++;
    if (real_fd >= 0) {                   /* real daemon: ~2 us per byte, like the DC */
        static struct timespec last; struct timespec now;
        do clock_gettime(CLOCK_MONOTONIC, &now);
        while ((now.tv_sec - last.tv_sec) * 1000000000L + (now.tv_nsec - last.tv_nsec) < 2000);
        last = now;
    }
    uint8_t miso = 0xFF;
    if (cs) {
        miso = osr;
        /* PIO: push RX, then immediately pull the next slot */
        if (fn) { osr = fifo[0]; memmove(fifo, fifo + 1, (size_t)--fn); dma_refill(); }
        else osr = fill;
        sd_rx(mosi);                      /* core1 sees byte k after slot k+1 is taken */
        sd_poll();
    }
    core0();
    return miso;
}
static void spi_set_cs(bool on) {         /* true = asserted (low) */
    if (cs && !on) {                      /* CS rise: firmware restarts the SM */
        sd_frame_end(); SD_FLUSH();
    }
    if (!cs && on) {                      /* SM restarted: first slot pulls fresh */
        if (fn) { osr = fifo[0]; memmove(fifo, fifo + 1, (size_t)--fn); dma_refill(); } else osr = fill;
    }
    cs = on;
}
static void spi_read_data(uint8_t *b, int n) { while (n--) *b++ = spi_rw_byte(0xFF); }
static void spi_write_data(const uint8_t *b, int n) { while (n--) spi_rw_byte(*b++); }
#define spi_read_byte() spi_rw_byte(0xFF)
#define spi_write_byte(b) spi_rw_byte(b)

/* ---- KOS sd.c, transcribed ---- */
#define CMD(n) ((n) | 0x40)
static bool byte_mode, initted;
static int sd_wait_ready(void) {
    spi_rw_byte(0xFF);
    for (long i = 0; i < 400000; i++) if (spi_rw_byte(0xFF) == 0xFF) return 0;
    return -1;
}
static int sd_send_cmd(uint8_t cmd, uint32_t arg) {
    if (sd_wait_ready()) return -1;
    uint8_t pkt[6] = { cmd, arg >> 24, arg >> 16, arg >> 8, arg, 0 };
    pkt[5] = (uint8_t)((sd_crc7(pkt, 5) << 1) | 1);
    for (int i = 0; i < 6; i++) spi_rw_byte(pkt[i]);
    if (cmd == CMD(12)) spi_rw_byte(0xFF);
    uint8_t rv; int i = 0;
    do { rv = spi_rw_byte(0xFF); ++i; } while ((rv & 0x80) && i < 20);
    if (rv & 0x80) return -1;
    return rv;
}
static int acmd41_loop(uint32_t arg) {
    int i = 0, rv;
    while (i++ < 5000) {
        if (sd_send_cmd(CMD(55), 0) > 1) return -1;
        if ((rv = sd_send_cmd(CMD(41), arg)) > 1) return -1;
        if (rv == 0) break;
    }
    return i == 5000 ? -2 : 0;
}
static int sd_init(void) {
    uint8_t buf[4];
    for (int i = 0; i < 10; ++i) spi_rw_byte(0xFF);
    spi_set_cs(true);
    if (sd_send_cmd(CMD(0), 0) != 1) { spi_set_cs(false); return -1; }
    if (sd_send_cmd(CMD(8), 0x1AA) == 1) {
        for (int i = 0; i < 4; i++) buf[i] = spi_rw_byte(0xFF);
        if ((buf[2] & 0x0F) != 1 || buf[3] != 0xAA) { spi_set_cs(false); return -2; }
        if (acmd41_loop(0x40000000)) { spi_set_cs(false); return -3; }
        if (sd_send_cmd(CMD(58), 0)) { spi_set_cs(false); return -4; }
        for (int i = 0; i < 4; i++) buf[i] = spi_rw_byte(0xFF);
        if (!(buf[0] & 0x40)) byte_mode = true;
    } else { spi_set_cs(false); return -5; }
    if (sd_send_cmd(CMD(59), 1)) { spi_set_cs(false); return -6; }
    spi_set_cs(false); spi_rw_byte(0xFF);
    initted = true;
    return 0;
}
static int read_data(int bytes, uint8_t *buf) {
    uint8_t b; int i = 0;
    do { b = spi_rw_byte(0xFF); ++i; } while (b == 0xFF && i < 50000);
    if (b != 0xFE) return -1;
    spi_read_data(buf, bytes);
    uint16_t crc = (uint16_t)((spi_read_byte() << 8) | spi_read_byte());
    return crc != sd_crc16(buf, bytes);
}
static int sd_read_blocks(uint32_t block, int count, uint8_t *buf) {
    int rv = 0;
    spi_set_cs(true);
    if (count == 1) {
        if (sd_send_cmd(CMD(17), block) || read_data(512, buf)) rv = -1;
    } else {
        if (sd_send_cmd(CMD(18), block)) rv = -1;
        else {
            while (count--) { if (read_data(512, buf)) { rv = -2; break; } buf += 512; }
            sd_send_cmd(CMD(12), 0);
        }
    }
    spi_set_cs(false); spi_rw_byte(0xFF);
    return rv;
}
static int write_data(uint8_t tag, const uint8_t *buf) {
    if (sd_wait_ready()) return -1;
    spi_write_byte(tag);
    uint16_t crc = sd_crc16(buf, 512);
    spi_write_data(buf, 512);
    spi_write_byte(crc >> 8); spi_write_byte((uint8_t)crc);
    uint8_t rv = spi_read_byte();
    return (rv & 0x1F) != 0x05 ? -1 : 0;
}
static int sd_write_blocks(uint32_t block, int count, const uint8_t *buf) {
    int rv = 0;
    spi_set_cs(true);
    if (count == 1) {
        if (sd_send_cmd(CMD(24), block) || write_data(0xFE, buf)) rv = -1;
    } else {
        sd_send_cmd(CMD(55), 0); sd_send_cmd(CMD(23), count);
        if (sd_send_cmd(CMD(25), block)) rv = -1;
        else {
            while (count--) { if (write_data(0xFC, buf)) { rv = -2; break; } buf += 512; }
            if (sd_wait_ready()) rv = -3;
            spi_rw_byte(0xFD);
        }
    }
    spi_set_cs(false); spi_rw_byte(0xFF);
    return rv;
}
static uint64_t sd_get_size(void) {
    uint8_t csd[16]; uint64_t rv = 0;
    spi_set_cs(true);
    if (sd_send_cmd(CMD(9), 0) || read_data(16, csd)) rv = (uint64_t)-1;
    else if ((csd[0] >> 6) == 1)
        rv = ((((uint64_t)csd[9]) | (uint64_t)(csd[8] << 8) | ((uint64_t)(csd[7] & 0x3F) << 16)) + 1) << 19;
    spi_set_cs(false); spi_rw_byte(0xFF);
    return rv;
}

static uint8_t ref_img[PBLK][512];       /* what the card should hold */
static void kos_write(uint32_t lba, int n, const uint8_t *d) {
    int r = sd_write_blocks(lba, n, d);
    if (r) { printf("write %u x%d -> %d at %u us\n", lba, n, r, clock_us); exit(1); }
    memcpy(ref_img[lba], d, (size_t)n * 512);
}
static void kos_check(uint32_t lba, int n, const char *what, int round) {
    static uint8_t b[64 * 512];
    memset(b, 0xEE, sizeof b);
    int r = sd_read_blocks(lba, n, b);
    if (r || memcmp(b, ref_img[lba], (size_t)n * 512)) {
        int s = 0; while (s < n && !memcmp(b + s * 512, ref_img[lba + s], 512)) s++;
        printf("%s round %d: read %u x%d -> %d, block %d wrong (card %s, got %02X %02X.., want %02X %02X..), every=%d\n",
               what, round, lba, n, r, s, s < n && !memcmp(pimg[lba + s], ref_img[lba + s], 512) ? "right" : "WRONG",
               b[s * 512], b[s * 512 + 1], ref_img[lba + s][0], ref_img[lba + s][1], core0_every);
        exit(1);
    }
}

int main(void) {
    memset(&card, 0, sizeof card); card.inserted = card.sdhc = card.v2 = true; card.latency = 3;
    for (uint32_t b = 0; b < PBLK; b++) for (int i = 0; i < 512; i++) ref_img[b][i] = pimg[b][i] = (uint8_t)(b * 7 + (uint32_t)i * 13);
    assert(sdl_init(&c));
    sd_card_init();
    sdl_src_attach(&src, &c);
    assert(sd.present);
    int r = sd_init(); assert(r == 0);
    srand(5);
    static uint8_t buf[64 * 512];
    int everies[] = { 1, 3, 20, 100 };
    const uint32_t FAT = 100, DIR = 200, DATA = 1024;
    for (int round = 0; round < 400; round++) {
        core0_every = everies[round % 4];
        int cl = 1 << (rand() % 4);                       /* cluster: 1, 2, 4, 8 blocks */
        uint32_t at = DATA + (uint32_t)(rand() % 2000);
        /* "fwrite": 16 KB in clusters, each cluster one write; FAT and directory blocks between */
        int nb = 32;
        for (int k = 0; k < nb; k += cl) {
            for (int i = 0; i < cl * 512; i++) buf[i] = (uint8_t)rand();
            card.slow = rand() % 4 == 0 ? (2000 + rand() % 20000) / core0_every : 0;   /* now and then a slow card (up to ~22 ms) */
            kos_write(at + (uint32_t)k, cl, buf);
            if (rand() % 3 == 0) kos_check(FAT, 1, "FAT read between", round);
            if (rand() % 3 == 0) { for (int i = 0; i < 512; i++) buf[i] = (uint8_t)rand(); kos_write(FAT + (uint32_t)(rand() % 4), 1, buf); }
        }
        for (int i = 0; i < 512; i++) buf[i] = (uint8_t)rand();
        kos_write(DIR, 1, buf);                           /* fclose: the directory entry */
        /* read back right away, in clusters, then once more in one go */
        for (int k = 0; k < nb; k += cl) kos_check(at + (uint32_t)k, cl, "read back", round);
        kos_check(at, nb, "read again", round);
    }
    if (sd.reinits || sd.rd_cut || sd.reinit_busy) { printf("KallistiOS started over %u times, reads cut %u\n", sd.reinits, sd.rd_cut); return 1; }
    printf("OK: 400 rounds of KOS cluster writes and read-backs through the slot card; %u restarts, busy longest %u us\n",
           sd.reinits, sd.busy_max_us);
    return 0;
}
