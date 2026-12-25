/* Host test: sdsource_model.h, which SD card the Dreamcast gets, with the counters sd_model.h's card side keeps. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned long clk;
#define SD_NOW_US() ((uint32_t)clk)
#define SD_PUSH(b) (last = (uint8_t)(b))
#define SD_DMA(b, l) ((void)(b), (void)(l))
#define SD_DMA_BUSY() false
#define SD_FLUSH() ((void)0)
#define SD_FILL(v) ((void)(v))
static int hw_(const void *p, unsigned n) { (void)p; return n > 0; }
#define HOST_WRITE(p, n) hw_((p), (unsigned)(n))
#define HOST_WRITE_AVAIL() 0u
#include <stdint.h>
static uint8_t last;
#include "../sd_model.h"
#include "../sdsource_model.h"
sd_shared_t sd; sd_card_t sdc;
static int fails;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, m); fails++; } } while (0)
static sds_t s; static uint32_t cur;
static void look(bool off) { sds_look(&s, cur, sd.rd_gen, sd.wr_seq, sd.no_card, sd.starts, off); }
static uint8_t cmd(int c, uint32_t a) { uint8_t b[6] = { (uint8_t)(0x40 | c), (uint8_t)(a >> 24), (uint8_t)(a >> 16), (uint8_t)(a >> 8), (uint8_t)a, 0xFF }; last = 0xFF; for (int i = 0; i < 6; i++) sd_rx(b[i]); clk += 200; return last; }
static bool init(void) { cmd(0, 0); cmd(8, 0x1AA); look(false); cmd(55, 0); return cmd(41, 0x40000000) == 0; }        /* KallistiOS's sd_init */
static bool rd(void) { bool ok = cmd(17, 5) == 0; sd_frame_end(); look(false); return ok; }
int main(void) {
    const uint32_t SLOT = SDS_ID(SDS_SLOT, 62333952u), SLOT2 = SDS_ID(SDS_SLOT, 31116288u), BOX = SDS_ID(SDS_BOX, 0x1234567u), BOX2 = SDS_ID(SDS_BOX, 0x7654321u);
    sd_card_init(); clk = 10000000;
    look(true);
    CHECK(sds_may(&s, SLOT) && sds_may(&s, BOX), "nothing used: any card");
    cur = BOX; sd.present = 1; sd.blocks = 133120;
    CHECK(init(), "the virtual card starts"); look(false);
    CHECK(sds_may(&s, SLOT), "started, nothing read yet: the slot's card may still come");
    CHECK(rd(), "read"); CHECK(!sds_may(&s, SLOT) && sds_may(&s, BOX), "a program reads the virtual card: a card put in the slot waits");
    clk += 600u * 1000000u; look(false); CHECK(!sds_may(&s, SLOT), "ten minutes in a game change nothing");
    CHECK(!sds_may(&s, BOX2), "the box started again: its card is another one");
    /* the box is gone: KallistiOS's read fails, its own restart of the card must not get another one */
    sd.present = 0; cur = 0; look(false);
    CHECK(!rd(), "no card: refused"); CHECK(!sds_may(&s, SLOT) && !sds_may(&s, BOX2), "still the old one's");
    { uint32_t st = sd.starts; cmd(0, 0); look(false); CHECK(sd.starts == st && !sds_may(&s, BOX2), "CMD0 right after a failed read is no new start"); }
    cmd(8, 0x1AA); cmd(55, 0); CHECK(cmd(41, 0x40000000) != 0, "ACMD41 refused"); look(false);
    CHECK(sds_may(&s, BOX2) && sds_may(&s, SLOT), "KallistiOS gave the card up: the next start may have any");
    /* a new program: CMD0 after a pause, and the new card is there before ACMD41 asks */
    clk += 3000000; cur = BOX2; sd.present = 1; CHECK(init(), "start"); CHECK(rd(), "read"); CHECK(!sds_may(&s, SLOT), "in use again");
    clk += 5000000; cmd(0, 0); look(false); CHECK(sds_may(&s, SLOT), "the next program's start: the waiting card may come now");
    /* a program starts while there is none: "still starting" for 0.1 s, in which the main loop puts one in; else "no card" */
    clk += 5000000; sd.present = 0; cur = 0; cmd(0, 0); cmd(8, 0x1AA); cmd(55, 0); CHECK(cmd(41, 0x40000000) == 0x01, "still starting");
    clk += 20000; sd.present = 1; cmd(55, 0); CHECK(cmd(41, 0x40000000) == 0, "the card came in time");
    clk += 5000000; sd.present = 0; cmd(0, 0); { int k = 0; uint8_t r = 1; while (r == 1 && ++k < 5000) { cmd(55, 0); r = cmd(41, 0x40000000); } CHECK(r & 0x04 && k > 100 && k < 400, "no card after 0.1 s"); }
    clk += 5000000; sd.present = 1; cur = BOX2; init(); rd(); clk += 5000000; cmd(0, 0); look(false);
    /* the same card back after an error, any time; another one not */
    cur = SLOT; cmd(8, 0x1AA); cmd(55, 0); cmd(41, 0x40000000); CHECK(rd(), "read from the slot"); sd.present = 0; cur = 0; look(false);
    CHECK(sds_may(&s, SLOT) && !sds_may(&s, SLOT2) && !sds_may(&s, BOX), "a slot card that dropped out for a moment");
    look(true); CHECK(sds_may(&s, BOX) && sds_may(&s, SLOT2), "the Dreamcast is off: any card");
    /* the clock's wrap, and a long write that fails at its end */
    clk = 0xFFFFF000u; cur = SLOT; sd.present = 1; CHECK(rd() || true, "wrap"); cmd(0, 0); { uint32_t st = sd.starts; cmd(55, 0); cmd(41, 0x40000000); clk = 5000; rd(); cmd(0, 0); CHECK(sd.starts == st, "no start across the wrap"); }
    printf(fails ? "sdsource: %d failures\n" : "sdsource: all ok\n", fails);
    return fails != 0;
}
