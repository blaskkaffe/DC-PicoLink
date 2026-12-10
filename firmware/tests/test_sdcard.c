/* Host test of sdcard_model.h against a simulated SPI-mode SD card: init (SDHC with CSD
   2.0, SDSC with CSD 1.0 and byte addresses, no card), reads with latency, writes with
   busy, and the block source feeding sd.slot[] for sd_model.h's card side. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#define SD_PUSH(b) ((void)(b))
#define SD_DMA(b, l) ((void)(b), (void)(l))
#define SD_DMA_BUSY() false
#define SD_FLUSH() ((void)0)
#define SD_FILL(v) ((void)(v))
#define HOST_WRITE(p, n) false
#define HOST_WRITE_AVAIL() 0u
#include "../sd_model.h"
sd_shared_t sd; sd_card_t sdc; sd_host_t sdh;

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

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
    int latency;               /* 0xFF bytes before a data token */
    int fail_reads;            /* the next N block reads answer an error */
    int corrupt;               /* the next N blocks sent have one bit flipped (a glitch on the wires) */
    bool streaming; uint32_t st_blk;   /* CMD18 */
    bool multi;                        /* CMD25: blocks with 0xFC until the 0xFD stop token */
    uint32_t cmds, cmd17, cmd18, cmd12, cmd24, cmd25, stops;
} card;
static uint32_t clock_us;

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
    if (card.wr_state == 3) { card.wr_state = card.multi ? 1 : 0; card.busy = 300; if (card.multi && card.wr_lba < PBLK - 1) card.wr_lba++; return 0xE5; }   /* xxx0 0101 accepted */
    if (card.busy) { card.busy--; return 0x00; }
    if (card.streaming && card.op >= card.on && card.st_blk < PBLK) { card.on = card.op = 0; block_out(card.st_blk++); }   /* the next block of the stream */
    uint8_t miso = card.op < card.on ? card.out[card.op++] : 0xFF;
    if (card.cn == 0 && (mosi & 0xC0) == 0x40) card.cmd[card.cn++] = mosi;
    else if (card.cn) { card.cmd[card.cn++] = mosi; if (card.cn == 6) { card.cn = 0; exec(); } }
    return miso;
}

static int speed;
#define SDL_XFER(b) xfer(b)
#define SDL_CS(on) (card.selected = (on), card.cn = card.selected ? card.cn : 0)   /* a real card keeps a CMD18 across CS: so does this one */
#define SDL_SLOW() (speed = 1)
#define SDL_FAST() (speed = 2)
#define SDL_NOW_US() (clock_us)
#include "../sdcard_model.h"

/* a block from the Dreamcast, as sd_model.h's card side puts it in the ring */
static void put_write(uint32_t lba, uint8_t v) {
    memset(sd.wr_ring[sd.wr_seq % SD_WR_SLOTS], v, 512);
    sd.wr_lbas[sd.wr_seq % SD_WR_SLOTS] = lba;
    sd.wr_seq++;
}

static void fill_img(uint32_t seed) {
    for (uint32_t b = 0; b < PBLK; b++) for (int i = 0; i < 512; i++) pimg[b][i] = (uint8_t)(b * 7 + (uint32_t)i * 13 + seed);
}

int main(void) {
    sdl_card_t c;
    /* no card */
    memset(&card, 0, sizeof card);
    CHECK(!sdl_init(&c) && c.why && strstr(c.why, "no card"));

    /* SDHC */
    memset(&card, 0, sizeof card); card.inserted = card.sdhc = card.v2 = true; card.latency = 40;
    fill_img(1);
    CHECK(sdl_init(&c) && c.sdhc && c.blocks == PBLK && speed == 2);
    uint8_t b[514];
    CHECK(sdl_read(&c, 123, b) && !memcmp(b, pimg[123], 512));
    uint16_t crc = sd_crc16(pimg[123], 512);
    CHECK(b[512] == (uint8_t)(crc >> 8) && b[513] == (uint8_t)crc);
    uint8_t w[512]; memset(w, 0x5A, sizeof w);
    CHECK(sdl_write(&c, 77, w) && c.busy);
    int polls = 0; while (sdl_write_busy(&c)) polls++;
    CHECK(polls > 100 && !memcmp(pimg[77], w, 512));
    CHECK(!sdl_read(&c, PBLK + 5, b));                  /* out of range: error */

    /* SDSC (byte addresses, CSD 1.0, CMD16) */
    memset(&card, 0, sizeof card); card.inserted = true; card.v2 = false; card.sdhc = false;
    fill_img(9);
    CHECK(sdl_init(&c) && !c.sdhc && c.blocks == 4096);
    CHECK(sdl_read(&c, 3000, b) && !memcmp(b, pimg[3000], 512));

    /* as the block source: a multi-block read stream and a write, like the card side does */
    memset(&card, 0, sizeof card); card.inserted = card.sdhc = card.v2 = true; card.latency = 3;
    fill_img(3);
    CHECK(sdl_init(&c));
    sd_card_init();
    sdl_src_t s;
    sdl_src_attach(&s, &c);
    CHECK(sd.present && sd.blocks == PBLK);
    sd_start_stream(1000, 0xFFFFFFFFu);                 /* CMD18 at 1000 */
    uint32_t got = 0;
    for (int it = 0; it < 2000 && got < 40; it++) {
        CHECK(sdl_src_poll(&s, &c, 2));
        uint32_t r = sd.rd_ready;
        CHECK((r >> 16) == (sd.rd_gen & 0xFFFF));
        uint32_t avail = (uint16_t)((r & 0xFFFF) - (uint16_t)sd.rd_consumed);
        CHECK(avail <= SD_SLOTS);
        if (avail) {                                      /* the card side takes one */
            uint8_t *sl = sd.slot[sd.rd_consumed % SD_SLOTS];
            CHECK(sl[0] == 0xFF && sl[2] == 0xFE);
            CHECK(!memcmp(sl + 3, pimg[1000 + got], 512));
            uint16_t cc = sd_crc16(pimg[1000 + got], 512);
            CHECK(sl[515] == (uint8_t)(cc >> 8) && sl[516] == (uint8_t)cc);
            sd.rd_consumed++; got++;
        }
        if (fails) break;
    }
    CHECK(got == 40);
    sd_stop_stream();
    sd_start_stream(5, 1);                               /* CMD17 at 5: a new stream */
    for (int it = 0; it < 10; it++) sdl_src_poll(&s, &c, 2);
    CHECK((sd.rd_ready & 0xFFFF) == 1 && !memcmp(sd.slot[0] + 3, pimg[5], 512));
    put_write(9, 0xC3);
    int n = 0; while (sd.wr_ack != sd.wr_seq && n < 10000) { sdl_src_poll(&s, &c, 2); n++; }
    CHECK(sd.wr_ack == sd.wr_seq && pimg[9][0] == 0xC3 && pimg[9][511] == 0xC3);
    /* one failed read is retried, the card stays */
    card.fail_reads = 1;
    sd_start_stream(60, 1);
    for (int it = 0; it < 10; it++) CHECK(sdl_src_poll(&s, &c, 2));
    CHECK((sd.rd_ready & 0xFFFF) == 1 && !memcmp(sd.slot[0] + 3, pimg[60], 512));
    /* found again under a running read (the web page's writes gave up meanwhile): the read is served */
    sd_start_stream(70, 1);
    sdl_src_attach(&s, &c);
    for (int it = 0; it < 10; it++) CHECK(sdl_src_poll(&s, &c, 2));
    CHECK((sd.rd_ready & 0xFFFF) == 1 && !memcmp(sd.slot[0] + 3, pimg[70], 512));
    sd_start_stream(80, 0xFFFFFFFFu);                    /* and inside a run: from the next block the Dreamcast takes */
    for (int it = 0; it < 20; it++) sdl_src_poll(&s, &c, 2);
    sd.rd_consumed = 2;
    sdl_src_attach(&s, &c);
    for (int it = 0; it < 20; it++) CHECK(sdl_src_poll(&s, &c, 2));
    CHECK((uint16_t)((sd.rd_ready & 0xFFFF) - 2) >= 1 && !memcmp(sd.slot[2 % SD_SLOTS] + 3, pimg[82], 512));
    sd_stop_stream();
    /* two in a row: gone */
    card.fail_reads = 2;
    sd_start_stream(61, 1);
    CHECK(!sdl_src_poll(&s, &c, 2));
    sdl_src_attach(&s, &c);
    /* a card stuck busy after a write: after 1 s the write is acknowledged (the DC is not left
       waiting) and the card counts as gone */
    put_write(11, 0x5A);
    CHECK(sdl_src_poll(&s, &c, 2));                      /* the write starts */
    card.busy = 1 << 30;
    bool gone = false; n = 0;
    while (!gone && n < 100000) { gone = !sdl_src_poll(&s, &c, 2); n++; clock_us += 100; }
    CHECK(gone && sd.wr_ack == sd.wr_seq);
    card.busy = 0;
    /* card pulled: the next read fails, the source reports it, detach keeps the DC from hanging */
    sd_start_stream(50, 0xFFFFFFFFu);
    card.inserted = false;
    CHECK(!sdl_src_poll(&s, &c, 2));
    sd.wr_seq++;
    sdl_src_detach(&s, &c);
    CHECK(!sd.present && sd.wr_ack == sd.wr_seq);

    /* streaming: a Dreamcast run of 200 blocks is one CMD18 on the card; a damaged block is
       read again; a write in between, a jump elsewhere and a single block all stop it first */
    memset(&card, 0, sizeof card); card.inserted = card.sdhc = card.v2 = true; card.latency = 2;
    fill_img(5);
    CHECK(sdl_init(&c));
    sdl_src_attach(&s, &c);
    sd_start_stream(300, 0xFFFFFFFFu);
    got = 0;
    for (int it = 0; it < 5000 && got < 200; it++) {
        if (got == 50) card.corrupt = 1;              /* once, mid-run */
        CHECK(sdl_src_poll(&s, &c, 2));
        uint32_t avail = (uint16_t)((sd.rd_ready & 0xFFFF) - (uint16_t)sd.rd_consumed);
        if (avail) {
            uint8_t *sl = sd.slot[sd.rd_consumed % SD_SLOTS];
            CHECK(!memcmp(sl + 3, pimg[300 + got], 512));
            uint16_t cc = sd_crc16(pimg[300 + got], 512);
            CHECK(sl[515] == (uint8_t)(cc >> 8) && sl[516] == (uint8_t)cc);
            sd.rd_consumed++; got++;
        }
        if (fails) break;
    }
    CHECK(got == 200);
    CHECK(c.crc_bad == 1);
    CHECK(card.cmd18 <= 3 && card.cmd17 <= 2);       /* one run (+1 after the damaged block), not 200 commands */
    printf("  200-block run: %u CMD18, %u CMD17, %u CMD12, %u bad CRC read again\n", card.cmd18, card.cmd17, card.cmd12, c.crc_bad);
    /* the Dreamcast continues where it stopped: the card's stream goes on (no new command)
       if the next block is where the stream is; read-ahead makes it a new one here */
    sd_stop_stream();
    uint32_t c18 = card.cmd18;
    sd_start_stream(2000, 0xFFFFFFFFu);              /* elsewhere: CMD12 + a new CMD18 */
    for (int it = 0; it < 20; it++) CHECK(sdl_src_poll(&s, &c, 2));
    CHECK(card.cmd18 == c18 + 1 && card.streaming);
    CHECK(!memcmp(sd.slot[0] + 3, pimg[2000], 512));
    put_write(2003, 0x77);   /* a write mid-stream: stops it first */
    n = 0; while (sd.wr_ack != sd.wr_seq && n < 10000) { CHECK(sdl_src_poll(&s, &c, 2)); n++; }
    CHECK(sd.wr_ack == sd.wr_seq && pimg[2003][0] == 0x77 && !card.streaming);
    sd_start_stream(2003, 1);                         /* single block: CMD17, sees the new data */
    for (int it = 0; it < 10; it++) CHECK(sdl_src_poll(&s, &c, 2));
    CHECK(!memcmp(sd.slot[0] + 3, pimg[2003], 512));
    /* SDSC streams with byte addresses */
    memset(&card, 0, sizeof card); card.inserted = true;
    fill_img(11);
    CHECK(sdl_init(&c) && !c.sdhc);
    sdl_src_attach(&s, &c);
    sd_start_stream(1500, 0xFFFFFFFFu);
    got = 0;
    for (int it = 0; it < 500 && got < 20; it++) {
        CHECK(sdl_src_poll(&s, &c, 2));
        if ((uint16_t)((sd.rd_ready & 0xFFFF) - (uint16_t)sd.rd_consumed)) {
            CHECK(!memcmp(sd.slot[sd.rd_consumed % SD_SLOTS] + 3, pimg[1500 + got], 512));
            sd.rd_consumed++; got++;
        }
    }
    CHECK(got == 20 && card.cmd18 == 1);
    sdl_src_detach(&s, &c);
    CHECK(!card.streaming);
    sd_stop_stream();                                    /* the Dreamcast's CMD12 (attach serves a running read) */
    /* written blocks in a row: the Dreamcast is up to SD_WR_SLOTS ahead, the card gets one CMD25 */
    {
        memset(&card, 0, sizeof card); card.inserted = card.sdhc = card.v2 = true; card.latency = 10;
        fill_img(5);
        sdl_card_t w; CHECK(sdl_init(&w));
        sdl_src_t ws; sd.wr_seq = sd.wr_ack = 0; sdl_src_attach(&ws, &w);
        uint32_t c25 = card.cmd25, c24 = card.cmd24;
        for (uint32_t i = 0; i < SD_WR_SLOTS; i++) put_write(300 + i, (uint8_t)(0x40 + i));
        CHECK(!sd_wr_room());                                        /* the card side would say busy now */
        int n = 0; while (sd.wr_ack != sd.wr_seq && n < 100000) { CHECK(sdl_src_poll(&ws, &w, 2)); n++; }
        CHECK(sd.wr_ack == sd.wr_seq && sd_wr_room());
        bool same = true;
        for (uint32_t i = 0; i < SD_WR_SLOTS; i++) same &= pimg[300 + i][0] == 0x40 + i && pimg[300 + i][511] == 0x40 + i;
        CHECK(same && card.cmd25 == c25 + 1 && card.cmd24 == c24 && w.wstreaming);
        /* more blocks of the same run keep going in the same CMD25, as the ring refills */
        for (int k = 0; k < 40; k++) {
            put_write(300 + SD_WR_SLOTS + (uint32_t)k, (uint8_t)k);
            while (!sd_wr_room() || (k == 39 && sd.wr_ack != sd.wr_seq)) sdl_src_poll(&ws, &w, 2);
        }
        n = 0; while (sd.wr_ack != sd.wr_seq && n < 100000) { sdl_src_poll(&ws, &w, 2); n++; }
        CHECK(card.cmd25 == c25 + 1 && pimg[300 + SD_WR_SLOTS + 39][7] == 39);
        /* a block elsewhere: the run is stopped (0xFD) and a new one starts there */
        put_write(900, 0x99);
        n = 0; while (sd.wr_ack != sd.wr_seq && n < 100000) { sdl_src_poll(&ws, &w, 2); n++; }
        CHECK(card.stops == 1 && card.cmd25 == c25 + 2 && pimg[900][0] == 0x99);
        /* a read of a block just written comes after the write, with the new data */
        put_write(1000, 0xAB);
        sd.rd_gen++; sd.rd_start = 1000; sd.rd_count = 1; sd.rd_consumed = 0;
        n = 0; while ((sd.rd_ready & 0xFFFF) < 1 && n < 100000) { sdl_src_poll(&ws, &w, 2); n++; }
        CHECK(sd.wr_ack == sd.wr_seq && sd.slot[0][SD_SLOT_HDR] == 0xAB && !w.wstreaming);
        /* quiet for 20 ms: the run ends by itself */
        put_write(1500, 0x11);
        n = 0; while (sd.wr_ack != sd.wr_seq && n < 100000) { sdl_src_poll(&ws, &w, 2); n++; }
        CHECK(w.wstreaming);
        uint32_t st = card.stops;
        clock_us += 25000; sdl_src_poll(&ws, &w, 2);
        CHECK(!w.wstreaming && card.stops == st + 1 && card.wr_state == 0);
        /* the Dreamcast's stop token (sd.wr_flush): the run ends at once and the card settles
           (src_busy 0), which is what core1 waits for before it lets the Dreamcast go on */
        put_write(1600, 0x21); put_write(1601, 0x22);
        n = 0; while (sd.wr_ack != sd.wr_seq && n < 100000) { sdl_src_poll(&ws, &w, 2); n++; }
        CHECK(w.wstreaming && sd.src_busy);                          /* blocks on the card, the run still open: not settled */
        sd.wr_flush++;
        n = 0; while (sd.src_busy && n < 100000) { sdl_src_poll(&ws, &w, 2); n++; }
        CHECK(!sd.src_busy && !w.wstreaming && !w.busy && pimg[1601][0] == 0x22);
        /* a CMD24 (flush with the block): written as one CMD24, settled when programmed */
        uint32_t c24b = card.cmd24, c25b = card.cmd25;
        put_write(1700, 0x31); sd.wr_flush++;
        n = 0; while ((sd.wr_ack != sd.wr_seq || sd.src_busy) && n < 100000) { sdl_src_poll(&ws, &w, 2); n++; }
        CHECK(card.cmd24 == c24b + 1 && card.cmd25 == c25b && !w.wstreaming && pimg[1700][0] == 0x31);
        sdl_src_detach(&ws, &w);
        CHECK(!w.wstreaming && !sd.src_busy);
    }
    /* the table CRC matches the bit-by-bit one */
    for (int k = 0; k < 50; k++) CHECK(sdl_crc16(pimg[k], 512) == sd_crc16(pimg[k], 512));

    printf(fails ? "sdcard: %d FAILED\n" : "sdcard: all ok (SDHC, SDSC, none, reads, writes, block source, read retry, stuck write, CMD18 runs, CRC re-read, written blocks ahead of the card in CMD25 runs)\n", fails);
    return fails != 0;
}
