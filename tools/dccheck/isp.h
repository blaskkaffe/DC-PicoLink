/* The Dreamcast's ISP settings in its flash: which copies there are and what they hold (host-testable).
 *
 * Flash partition 2 ("block allocated", 16 KB) holds 64-byte blocks: a 2-byte block id, 60 bytes,
 * a CRC-16 (CCITT, start 0xFFFF, inverted) over the first 62. A bitmap at the end of the partition
 * says which blocks are used (bit 0 = used); the last used block with an id is that id's current
 * version (a new version is written into a free block, so nothing is erased). Layouts from
 * KallistiOS's flashrom.c (Sam Steele's and others' findings).
 *
 * Programs keep their own copies of the dial-up settings, and games read one of them:
 *   Dreamkey / Dreampassport: blocks C6 C7 C8 (login 28, password 16, phone 27, DNS)
 *   PlanetWeb (US browsers, 4x4 Evolution and other US games): 80..84 (prefixes, modem string)
 *                and C0 C1 C2 (login, password, area code + phone, DNS)
 *   SEGA (E0..EB: IP settings, mail, login E8, password E9, modem string EB; Dreamkey 3.0)
 * Alien Front Online does not see Dreamkey 3.0's settings (Dreamcast Live), so a console set up
 * with it alone has no copy AFO reads. dccheck shows all of them; making them agree is the next step.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#define ISP_BLK 64
#define ISP_CRC_OFF 62

static inline uint16_t isp_crc(const uint8_t *b) {
    uint16_t c = 0xFFFF;
    for (int i = 0; i < ISP_CRC_OFF; i++) {
        c ^= (uint16_t)(b[i] << 8);
        for (int k = 0; k < 8; k++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return (uint16_t)(c ^ 0xFFFF);
}
static inline uint16_t isp__r16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* the bitmap's size in bytes for a partition of `size` bytes (as KallistiOS works it out) */
static inline size_t isp_bitmap_bytes(size_t size) {
    size_t bits = size / ISP_BLK;
    bits = (bits + 64 * 8 - 1) & ~(size_t)(64 * 8 - 1);
    return bits / 8;
}
/* the number of user blocks (physical block 0 is the "KATANA_FLASH" header) */
static inline size_t isp_blocks(size_t size) { return (size - isp_bitmap_bytes(size)) / ISP_BLK - 1; }

/* the current version of block `id` in the partition image p (size bytes); NULL if none */
static inline const uint8_t *isp_block(const uint8_t *p, size_t size, uint16_t id) {
    if (size < 2 * ISP_BLK || memcmp(p, "KATANA_FLASH____", 16) != 0) return NULL;
    size_t bm = isp_bitmap_bytes(size), nb = isp_blocks(size);
    const uint8_t *bitmap = p + size - bm, *found = NULL;
    for (size_t i = 0; i < nb && i < bm * 8; i++) {
        if (bitmap[i / 8] & (0x80 >> (i % 8))) break;            /* the first free block: the end of the used ones */
        const uint8_t *b = p + (i + 1) * ISP_BLK;
        if (isp__r16(b) == id && isp__r16(b + ISP_CRC_OFF) == isp_crc(b)) found = b;
    }
    return found;
}

/* a text field into a C string (stops at NUL; non-printable shown as ?) */
static inline void isp__str(char *out, size_t cap, const uint8_t *f, size_t n) {
    size_t o = 0;
    for (size_t i = 0; i < n && f[i] && o + 1 < cap; i++) out[o++] = (f[i] >= 32 && f[i] < 127) ? (char)f[i] : '?';
    out[o] = 0;
}

typedef struct {
    bool present;
    char login[32], phone[40], modem[52];
    bool pass_set;
    uint8_t dns1[4], dns2[4];
    bool has_dns;
} isp_set_t;
typedef struct { isp_set_t dk, pw, sega; } isp_all_t;

static inline void isp_read(const uint8_t *p, size_t size, isp_all_t *a) {
    memset(a, 0, sizeof *a);
    const uint8_t *b;
    /* Dreamkey / Dreampassport */
    const uint8_t *c6 = isp_block(p, size, 0xC6), *c7 = isp_block(p, size, 0xC7), *c8 = isp_block(p, size, 0xC8);
    if (c6) {
        isp_set_t *s = &a->dk; s->present = true;
        isp__str(s->login, sizeof s->login, c6 + 6, 28);
        s->pass_set = c6[34] != 0;
        char p1[16], p2[20]; isp__str(p1, sizeof p1, c6 + 50, 12); isp__str(p2, sizeof p2, c7 ? c7 + 2 : (const uint8_t *)"", c7 ? 15 : 0);
        snprintf(s->phone, sizeof s->phone, "%s%s", p1, p2);
        if (c8) { memcpy(s->dns1, c8 + 2 + 8 + 27 + 13, 4); memcpy(s->dns2, c8 + 2 + 8 + 27 + 13 + 4, 4); s->has_dns = true; }
    }
    /* PlanetWeb */
    const uint8_t *b80 = isp_block(p, size, 0x80), *c0 = isp_block(p, size, 0xC0), *c1 = isp_block(p, size, 0xC1), *c2 = isp_block(p, size, 0xC2);
    if (b80 && !memcmp(b80 + 2, "PWBrowser", 9) && c0) {
        isp_set_t *s = &a->pw; s->present = true;
        isp__str(s->login, sizeof s->login, c0 + 10, 28);
        s->pass_set = c0[38] != 0;
        char ac[8], p1[8], p2[24];
        isp__str(ac, sizeof ac, c0 + 54, 5); isp__str(p1, sizeof p1, c0 + 59, 3);
        isp__str(p2, sizeof p2, c1 ? c1 + 2 : (const uint8_t *)"", c1 ? 22 : 0);
        snprintf(s->phone, sizeof s->phone, "%s%s%s", ac, p1, p2);
        if (c2) { memcpy(s->dns1, c2 + 54, 4); memcpy(s->dns2, c2 + 58, 4); s->has_dns = true; }
        const uint8_t *b82 = isp_block(p, size, 0x82), *b83 = isp_block(p, size, 0x83);
        if (b82) { char m1[32], m2[4]; isp__str(m1, sizeof m1, b82 + 32, 30); isp__str(m2, sizeof m2, b83 ? b83 + 2 : (const uint8_t *)"", b83 ? 2 : 0); snprintf(s->modem, sizeof s->modem, "%s%s", m1, m2); }
    }
    /* SEGA E0..EB */
    const uint8_t *e8 = isp_block(p, size, 0xE8), *e9 = isp_block(p, size, 0xE9), *e0 = isp_block(p, size, 0xE0), *eb = isp_block(p, size, 0xEB);
    if (e8 || e9 || e0) {
        isp_set_t *s = &a->sega; s->present = true;
        if (e8) isp__str(s->login, sizeof s->login, e8 + 54, 8);
        if (e9) s->pass_set = e9[42] != 0;
        if (e0) { memcpy(s->dns1, e0 + 22, 4); memcpy(s->dns2, e0 + 26, 4); s->has_dns = true; }
        if (eb) isp__str(s->modem, sizeof s->modem, eb + 14, 48);
    }
    (void)b;
}

static inline void isp_dns_text(const isp_set_t *s, char *out, size_t cap) {
    if (!s->has_dns) snprintf(out, cap, "-");
    else if (!(s->dns1[0] | s->dns1[1] | s->dns1[2] | s->dns1[3])) snprintf(out, cap, "auto");
    else snprintf(out, cap, "%u.%u.%u.%u", s->dns1[0], s->dns1[1], s->dns1[2], s->dns1[3]);
}
/* one line per copy: "login dream, password set, phone 1111111, DNS auto" or "none" */
static inline void isp_set_text(const isp_set_t *s, char *out, size_t cap) {
    if (!s->present) { snprintf(out, cap, "none"); return; }
    char d[20]; isp_dns_text(s, d, sizeof d);
    snprintf(out, cap, "login %.20s, %s, phone %.20s, DNS %s", s->login[0] ? s->login : "-", s->pass_set ? "password set" : "no password",
             s->phone[0] ? s->phone : "-", d);
}
/* digits of a phone number, for comparing copies (dashes, spaces and brackets ignored) */
static inline void isp_digits(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (; *in && o + 1 < cap; in++) if ((*in >= '0' && *in <= '9') || *in == '*' || *in == '#') out[o++] = *in;
    out[o] = 0;
}

/* --- for tests (and, later, the writer): put a block into the first free place and mark it used --- */
static inline bool isp_append(uint8_t *p, size_t size, uint16_t id, const uint8_t data60[60]) {
    size_t bm = isp_bitmap_bytes(size), nb = isp_blocks(size);
    uint8_t *bitmap = p + size - bm;
    for (size_t i = 0; i < nb && i < bm * 8; i++) {
        if (!(bitmap[i / 8] & (0x80 >> (i % 8)))) continue;
        uint8_t *b = p + (i + 1) * ISP_BLK;
        b[0] = (uint8_t)id; b[1] = (uint8_t)(id >> 8);
        memcpy(b + 2, data60, 60);
        uint16_t c = isp_crc(b); b[62] = (uint8_t)c; b[63] = (uint8_t)(c >> 8);
        bitmap[i / 8] &= (uint8_t)~(0x80 >> (i % 8));
        return true;
    }
    return false;
}
