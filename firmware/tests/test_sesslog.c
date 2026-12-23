/* Host test: sesslog_model.h, the session log kept in flash. A simulated NOR flash (writes only
   clear bits, erase sets a sector to 0xFF), power cut after every possible number of operations,
   with a part of the cut write landing. After each cut: what comes back is the stream's text up to
   where the power went (at most the cut write's bytes missing), the newest ~120 KB of it, nothing
   from the middle missing; and logging goes on from there. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "../sesslog_model.h"

#define NS 8u
static uint8_t fl[NS * SL_SECT];
static long ops, cut_at = -1; static bool dead; static uint32_t part;
static int rd(void *c, uint32_t a, void *p, uint32_t n) { (void)c; memcpy(p, fl + a, n); return 0; }
static int wr(void *c, uint32_t a, const void *p, uint32_t n) {
    (void)c; if (dead) return -1;
    uint32_t k = n;
    if (++ops == cut_at) { dead = true; k = part % (n + 1); }
    for (uint32_t i = 0; i < k; i++) fl[a + i] &= ((const uint8_t *)p)[i];
    return dead ? -1 : 0;
}
static int er(void *c, uint32_t a) {
    (void)c; if (dead) return -1;
    if (++ops == cut_at) { dead = true; memset(fl + a, 0xFF, part % SL_SECT); return -1; }   /* half erased */
    memset(fl + a, 0xFF, SL_SECT); return 0;
}
static char got[NS * SL_SECT]; static uint32_t gn;
static void out(void *c, const char *p, uint32_t n) { (void)c; memcpy(got + gn, p, n); gn += n; }

static char stream[200000], expect[200000];
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL " __VA_ARGS__); printf("\n"); fails++; return; } } while (0)

static void one(long cut, uint32_t prt, bool busy_erases, uint32_t ahead) {
    memset(fl, 0xFF, sizeof fl); ops = 0; dead = false; cut_at = cut; part = prt;
    sl_t s = { rd, wr, er, NULL, NS, 0 };
    sl_open(&s);
    uint32_t acked = 0;
    srand((unsigned)cut);
    while (acked < sizeof stream - 200 && !dead) {
        uint32_t n = 1 + (uint32_t)(rand() % 180);
        if (!(rand() % 7)) sl_prepare(&s, ahead);
        bool may = busy_erases || rand() % 3;
        uint32_t k = sl_append(&s, stream + acked, n, may);
        acked += k;
        if (k < n && !dead && may) CHECK(0, "append refused with erasing allowed (cut %ld)", cut);
    }
    if (!dead) return;                                     /* this cut point was never reached */
    /* power back */
    dead = false; cut_at = -1;
    sl_t r = { rd, wr, er, NULL, NS, 0 };
    sl_open(&r);
    gn = 0; sl_load(&r, out, NULL);
    /* got must be stream[x .. y) with acked <= y <= acked + 180, and contiguous */
    uint32_t cap = (NS - 1 - ahead) * (SL_SECT - SL_HDR);     /* what is erased ahead holds nothing */
    CHECK(gn <= acked + 180, "more came back than was written (cut %ld)", cut);
    uint32_t y = 0; bool found = false;
    for (uint32_t end = acked; end <= acked + 180 && end <= sizeof stream; end++)
        if (end >= gn && !memcmp(got, expect + end - gn, gn)) { y = end; found = true; break; }
    CHECK(found, "what came back is not the stream's tail (cut %ld, %u bytes)", cut, gn);
    CHECK(gn >= (acked < cap ? acked : cap) - (acked < cap ? 0 : 0) || gn >= cap, "too little came back: %u of %u (cut %ld)", gn, acked, cut);
    /* logging goes on after the restart, and the old text stays before the new */
    const char *more = "after the restart\n";
    CHECK(sl_append(&r, more, (uint32_t)strlen(more), true) == strlen(more), "no logging after the restart (cut %ld)", cut);
    sl_t r2 = { rd, wr, er, NULL, NS, 0 };
    sl_open(&r2); gn = 0; sl_load(&r2, out, NULL);
    CHECK(gn >= strlen(more) && !memcmp(got + gn - strlen(more), more, strlen(more)), "the new text is not at the end (cut %ld)", cut);
    (void)y;
}

int main(void) {
    for (size_t i = 0; i < sizeof stream; i++) { stream[i] = (char)(32 + (i * 7 + i / 97) % 95); if (i % 61 == 60) stream[i] = '\n'; }
    stream[5000] = (char)0xFF;                             /* never written as 0xFF */
    memcpy(expect, stream, sizeof stream); expect[5000] = '?';
    for (long cut = 1; cut < 1400; cut++) { one(cut, (uint32_t)(cut * 37), true, 1); one(cut, (uint32_t)(cut * 91), false, 1); one(cut, (uint32_t)(cut * 53), false, 4); }
    /* clear: nothing comes back, and the next text does */
    memset(fl, 0xFF, sizeof fl); ops = 0; dead = false; cut_at = -1;
    sl_t s = { rd, wr, er, NULL, NS, 0 };
    sl_open(&s); sl_append(&s, stream, 20000, true);
    sl_clear(&s);
    sl_t r = { rd, wr, er, NULL, NS, 0 };
    sl_open(&r); gn = 0; sl_load(&r, out, NULL);
    if (gn) { printf("FAIL %u bytes back after clear\n", gn); fails++; }
    if (sl_append(&s, "new\n", 4, false) != 4) { printf("FAIL no text right after clear without erasing\n"); fails++; }
    sl_open(&r); gn = 0; sl_load(&r, out, NULL);
    if (gn != 4 || memcmp(got, "new\n", 4)) { printf("FAIL after clear: %u bytes\n", gn); fails++; }
    /* erased ahead: that many sectors take text with no erasing, and no more */
    memset(fl, 0xFF, sizeof fl); sl_open(&s); sl_append(&s, stream, 30000, true);
    int pn = 0; while (sl_prepare(&s, 5)) pn++;
    uint32_t room = SL_SECT - s.off + 5 * (SL_SECT - SL_HDR), took = sl_append(&s, stream, 60000, false);
    if (pn != 5 || took != room) { printf("FAIL %d erased ahead, took %u of %u without erasing\n", pn, took, room); fails++; }
    /* cleared during a session: nothing of the old text once the new one is in, with no erase; the old one until then */
    memset(fl, 0xFF, sizeof fl); sl_open(&s); sl_append(&s, stream, 25000, true); sl_prepare(&s, 2);
    sl_forget(&s);
    sl_open(&r); gn = 0; sl_load(&r, out, NULL);
    if (!gn) { printf("FAIL the old text is gone before the new one is there\n"); fails++; }
    if (sl_append(&s, "started\n", 8, false) != 8) { printf("FAIL no text after a clear in a session\n"); fails++; }
    sl_open(&r); gn = 0; sl_load(&r, out, NULL);
    if (gn != 8 || memcmp(got, "started\n", 8)) { printf("FAIL after a clear in a session: %u bytes back\n", gn); fails++; }
    for (int i = 0; i < 9; i++) { sl_append(&r, stream, 4000, true); }         /* round the ring again */
    gn = 0; sl_load(&r, out, NULL);
    if (gn < 5 * 4000 || memcmp(got + gn - 4000, stream, 3000)) { printf("FAIL the ring after a clear in a session: %u bytes\n", gn); fails++; }
    /* no 0xFF in flash text */
    sl_open(&r); sl_append(&r, stream + 4990, 20, true); gn = 0; sl_load(&r, out, NULL);
    if (memchr(got, 0xFF, gn)) { printf("FAIL a 0xFF was written\n"); fails++; }
    printf(fails ? "sesslog: %d failures\n" : "sesslog: all ok (power cut at each of 1400 steps, twice; clear; no 0xFF)\n", fails);
    return fails != 0;
}
