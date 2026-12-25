/*
 * Which SD card the Dreamcast gets (host-compilable: tests/test_sdsource.c). There are three to give: the card in
 * the slot, the box's virtual one (vcardlink_model.h) and the Pi's image. A program that has a card mounted keeps
 * its FAT in memory, and KallistiOS starts the card again after a failed read or write by itself and goes on: put
 * another card under it and the old card's FAT is written over the new one's (a real card then loses its files, or
 * openMenu's saves on the virtual one are taken for deleted). So the card a program used is only followed by
 * another one when no program can have it mounted any more:
 *  - the Dreamcast was off,
 *  - a program starts the card (CMD0 after 2 s without card traffic, sd_model.h starts), or
 *  - it asked for a card while there was none (ACMD41 refused): KallistiOS gives the card up then, and only a new
 *    start of it comes back.
 * The same card (id) may come back at any time.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define SDS_SLOT 0x40000000u                            /* + its size in blocks: a swap for one of the same size is not seen */
#define SDS_BOX  0x80000000u                            /* + the box's id of its card */
#define SDS_PI   0xC0000000u
#define SDS_ID(kind, x) ((kind) | ((x) & 0x3FFFFFFFu))

typedef struct { uint32_t used, gen, wr, none, starts; } sds_t;  /* used: the card the Dreamcast may have mounted, 0 none */

/* call before every change and look: cur = the card it has now (0: none); gen, wr: its counters of reads and written
   blocks; none: how often it asked for a card and got none; starts: programs that started it; off: the Dreamcast is
   off. A start and reads after it seen in one look: used (the safe answer) */
static inline void sds_look(sds_t *s, uint32_t cur, uint32_t gen, uint32_t wr, uint32_t none, uint32_t starts, bool off) {
    if (none != s->none || starts != s->starts || off) s->used = 0;
    if ((gen != s->gen || wr != s->wr) && cur && !off) s->used = cur;
    s->gen = gen; s->wr = wr; s->none = none; s->starts = starts;
}
static inline bool sds_may(const sds_t *s, uint32_t id) { return !s->used || s->used == id; }
