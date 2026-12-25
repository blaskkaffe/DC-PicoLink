/*
 * The virtual SD card over the link (LINK_CH_SD, beside sdlink_model.h's messages): with no card in the
 * cable's slot, the box's made-up card (vcard_model.h: openMenu's Serial VMU folder in the box's flash) is the
 * block source of the SD emulation (sd_model.h), so the Dreamcast sees an SD card where there is none.
 *
 *   box -> cable                                    cable -> box
 *     'V' on:u8 blocks:u32   the box has a card (0:   'r' gen:u16 lba:u32 n:u8   n blocks, please
 *         id:u32             no more); every second   'w' seq:u16 lba:u32 data[512]  a written block
 *                            id: this card; another one after the box started again (its files lie elsewhere then)
 *     'd' gen:u16 lba:u32 data[512] crc:u16 (as on
 *                            the SD bus, high first)
 *     'a' seq:u16            the written block is held    'i'   the Dreamcast starts the card anew
 * Integers little-endian. The link drops a damaged packet, so both requests are repeated: a read after
 * VCL_RD_AGAIN_US without its next block, a write after VCL_WR_AGAIN_US without its 'a' (writing the same block
 * twice changes nothing). KallistiOS gives a block 50-100 ms and a write 500 ms.
 * 'i': a program starts the card (sd_model.h starts: CMD0 with no card traffic in the seconds before). KallistiOS
 * also starts the card over after a failed read, with the card still mounted (it must stay as it is then), but that
 * follows the read at once.
 * A card in the slot and the Pi's dcsd come before this one (main.c). The box silent for VCL_GONE_US: the card is
 * taken out, a waiting write is let go.
 * Host-compilable: tests/test_vcardlink.c (FatFs on top, a link that loses packets).
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define VCL_RD_AGAIN_US   15000u
#define VCL_WR_AGAIN_US   60000u
#define VCL_GONE_US     4000000u
#define VCL_OFFER_US    1000000u

static inline void vcl__p16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void vcl__p32(uint8_t *p, uint32_t v) { vcl__p16(p, v); vcl__p16(p + 2, v >> 16); }
static inline uint32_t vcl__g16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static inline uint32_t vcl__g32(const uint8_t *p) { return vcl__g16(p) | vcl__g16(p + 2) << 16; }

/* ---- the cable: a source of sd_model.h's blocks. The includer defines VCL_SEND(p, n): queue one packet to the
   box, false = no room (tried again) ---- */
#ifdef VCL_SEND
#ifndef VCL_ATTR
#define VCL_ATTR
#endif
typedef struct {
    bool offered, on;                 /* the box has a card; it is the Dreamcast's card now */
    uint32_t blocks, id, t_offer;
    uint32_t gen, start, count, ready, asked, t_ask;
    bool w_out; uint32_t t_w;         /* block wr_ack + 1 is on its way */
    uint32_t reads, writes, again;
    uint32_t inits; bool say_i;       /* the last sd.starts seen */
} vcl_cable_t;

static VCL_ATTR void vcl_detach(vcl_cable_t *z) {
    if (!z->on) return;
    z->on = false; z->w_out = false;
    sd.present = 0;
    sd.wr_ack = sd.wr_seq;                             /* the Dreamcast is not left waiting */
    sd.src_busy = 0;
}
static VCL_ATTR void vcl_attach(vcl_cable_t *z) {
    z->w_out = false; sd.wr_ack = sd.wr_seq; sd.src_busy = 0;
    z->gen = sd.rd_gen;                                /* a read already waiting goes on from where it stands (as sdl_src_attach) */
    __sync_synchronize();
    z->start = sd.rd_start; z->count = sd.rd_count; z->ready = z->asked = sd.rd_consumed;
    sd.rd_ready = ((z->gen & 0xFFFF) << 16) | (z->ready & 0xFFFF);
    sd.blocks = z->blocks & ~1023u;
    sd.readonly = 0;
    __sync_synchronize();
    z->on = true;
    sd.present = sd.blocks != 0;
}
/* a packet from the box; false: not one of these */
static VCL_ATTR bool vcl_cable_rx(vcl_cable_t *z, const uint8_t *p, size_t n, uint32_t now) {
    if (!n) return false;
    if (p[0] == 'V' && n >= 6) {
        uint32_t id = n >= 10 ? vcl__g32(p + 6) : 0;
        z->blocks = vcl__g32(p + 2); z->offered = p[1] && z->blocks; z->t_offer = now;
        if (!z->offered || id != z->id) vcl_detach(z);   /* another card: whether the Dreamcast gets it is main.c's choice (sdsource_model.h) */
        z->id = id;
        return true;
    }
    if (p[0] == 'd' && n >= 7 + 514) {
        uint32_t lim = sd.rd_consumed + SD_SLOTS;
        if (z->on && z->gen == sd.rd_gen && vcl__g16(p + 1) == (z->gen & 0xFFFF) && vcl__g32(p + 3) == z->start + z->ready && z->ready < lim) {
            memcpy(&sd.slot[z->ready % SD_SLOTS][SD_SLOT_HDR], p + 7, 514);
            z->ready++; z->reads++; z->t_ask = now;
            if (z->asked < z->ready) z->asked = z->ready;
            __sync_synchronize();
            sd.rd_ready = ((z->gen & 0xFFFF) << 16) | (z->ready & 0xFFFF);
        }
        return true;
    }
    if (p[0] == 'a' && n >= 3) {
        if (z->on && z->w_out && vcl__g16(p + 1) == ((sd.wr_ack + 1) & 0xFFFF)) {
            z->w_out = false; z->writes++;
            sd.wr_ack = sd.wr_ack + 1;
            sd.src_busy = sd.wr_ack != sd.wr_seq;
        }
        return true;
    }
    return false;
}
/* call often while it is the Dreamcast's card */
static VCL_ATTR void vcl_cable_poll(vcl_cable_t *z, uint32_t now) {
    static uint8_t m[7 + 512];
    if (z->offered && (uint32_t)(now - z->t_offer) > VCL_GONE_US) { z->offered = false; vcl_detach(z); }
    if (sd.starts != z->inits) { z->inits = sd.starts; z->say_i = true; }
    if (!z->on) return;
    if (z->say_i) { m[0] = 'i'; if (!VCL_SEND(m, 1)) return; z->say_i = false; }
    if (sd.wr_ack != sd.wr_seq) {                      /* written blocks first, in order */
        sd.src_busy = 1;
        if (!z->w_out || (uint32_t)(now - z->t_w) > VCL_WR_AGAIN_US) {
            uint32_t seq = sd.wr_ack + 1;
            __sync_synchronize();
            m[0] = 'w'; vcl__p16(m + 1, seq); vcl__p32(m + 3, sd_wr_lba(seq)); memcpy(m + 7, sd_wr_data(seq), 512);
            if (VCL_SEND(m, sizeof m)) { if (z->w_out) z->again++; z->w_out = true; z->t_w = now; }
        }
        return;                                        /* a read comes after the writes before it */
    }
    uint32_t g = sd.rd_gen;
    if (g != z->gen) {
        __sync_synchronize();
        z->gen = g; z->start = sd.rd_start; z->count = sd.rd_count; z->ready = z->asked = 0;
        sd.rd_ready = (g & 0xFFFF) << 16;
    }
    if (!z->count) return;
    uint32_t lim = sd.rd_consumed + SD_SLOTS;
    if (z->count != 0xFFFFFFFFu && lim > z->count) lim = z->count;
    if (z->start >= sd.blocks) return;
    if (z->start + lim > sd.blocks) lim = sd.blocks - z->start;
    if (z->asked > z->ready && (uint32_t)(now - z->t_ask) > VCL_RD_AGAIN_US) { z->asked = z->ready; z->again++; }
    if (z->asked >= lim) return;
    m[0] = 'r'; vcl__p16(m + 1, g); vcl__p32(m + 3, z->start + z->asked); m[7] = (uint8_t)(lim - z->asked);
    if (VCL_SEND(m, 8)) { if (z->asked == z->ready) z->t_ask = now; z->asked = lim; }
}
#endif

/* ---- the box: answers from the virtual card. The includer has vcard_model.h in and defines
   VCL_REPLY(p, n) (false: no room) ---- */
#ifdef VCL_REPLY
#ifndef VCL_ON_START
#define VCL_ON_START(v) false             /* before a new layout: true = there are files to put in, lay it out */
#endif
#define VCL_FRESH_AT 32u                  /* blocks held before a new start is worth a new layout */
static inline uint16_t vcl_crc16(const uint8_t *p, size_t n) {
    uint16_t c = 0;
    while (n--) { c = (uint16_t)((c >> 8) | (c << 8)); c ^= *p++; c ^= (uint8_t)(c & 0xFF) >> 4; c ^= (uint16_t)(c << 12); c ^= (uint16_t)((c & 0xFF) << 5); }
    return c;
}
/* 0: done; 'r'/'w': it was a read / a write; -1: not for this; -2: a written block has no room (commit, then the
   cable sends it again) */
static inline int vcl_box_rx(vc_t *v, const uint8_t *p, size_t n) {
    static uint8_t m[7 + 514];
    if (p[0] == 'i') { if (!v->writes_since_commit && (VCL_ON_START(v) || v->ovn > VCL_FRESH_AT)) vc_fresh(v); return 0; }
    if (n >= 8 && p[0] == 'r') {
        uint32_t lba = vcl__g32(p + 3);
        m[0] = 'd'; memcpy(m + 1, p + 1, 2);
        for (uint32_t k = 0; k < p[7] && k < 16; k++) {
            if (!vc_read(v, lba + k, m + 7)) break;
            vcl__p32(m + 3, lba + k);
            uint16_t c = vcl_crc16(m + 7, 512); m[519] = (uint8_t)(c >> 8); m[520] = (uint8_t)c;
            if (!VCL_REPLY(m, sizeof m)) break;        /* the cable asks again */
        }
        return 'r';
    }
    if (n >= 7 + 512 && p[0] == 'w') {
        if (!vc_write(v, vcl__g32(p + 3), p + 7)) return -2;
        uint8_t a[3] = { 'a', p[1], p[2] };
        (void)VCL_REPLY(a, 3);
        return 'w';
    }
    return -1;
}
#endif
