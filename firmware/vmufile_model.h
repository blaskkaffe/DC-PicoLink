/* VMU save files: the directory entry and the file formats people use (host-compilable).
 *
 *  - directory entry (32 bytes, the VMU's own): type 0x33 data / 0xCC game, copy flag, first
 *    block, file name (12), time (BCD: century, year, month, day, hour, minute, second,
 *    weekday), size in blocks, header offset in blocks.
 *  - .VMS: the file's bytes as on the VMU. .VMI (108 bytes) describes it: checksum (the first
 *    four bytes of the .VMS name AND "SEGA"), description, copyright, date, version 0, file
 *    number 1, .VMS name (8), VMU file name (12), mode (bit 1 game, bit 0 copy protected),
 *    size in bytes. The pair is what DreamPi/dreamcast.online and most tools use.
 *  - .DCI (Nexus card dumps, emulators): the directory entry, then the file with every 4-byte
 *    word byte-reversed.
 * The save store (savestore_model.h) keeps the bytes with the directory entry as its meta; the
 * cloud gets .VMS + .VMI (readable by other tools) and a .DCI per version.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#define VF_DIRENT 32
#define VF_VMI    108
#define VF_BLK    512

typedef struct {
    uint8_t type;            /* 0x33 data, 0xCC game */
    uint8_t copy;            /* 0x00 copy allowed, 0xFF protected */
    uint16_t first;
    char name[13];           /* NUL-terminated, trailing spaces kept as on the VMU */
    uint16_t year; uint8_t month, day, hour, min, sec, wday;
    uint16_t blocks, hdr_off;
} vf_dirent_t;

static inline uint8_t vf__bcd(unsigned v) { return (uint8_t)((v / 10) << 4 | (v % 10)); }
static inline unsigned vf__unbcd(uint8_t b) { return (unsigned)(b >> 4) * 10 + (b & 15); }

static inline bool vf_dirent_parse(const uint8_t *d, vf_dirent_t *e) {
    memset(e, 0, sizeof *e);
    if (d[0] != 0x33 && d[0] != 0xCC) return false;
    e->type = d[0]; e->copy = d[1]; e->first = (uint16_t)(d[2] | d[3] << 8);
    memcpy(e->name, d + 4, 12); e->name[12] = 0;
    e->year = (uint16_t)(vf__unbcd(d[16]) * 100 + vf__unbcd(d[17]));
    e->month = (uint8_t)vf__unbcd(d[18]); e->day = (uint8_t)vf__unbcd(d[19]);
    e->hour = (uint8_t)vf__unbcd(d[20]); e->min = (uint8_t)vf__unbcd(d[21]); e->sec = (uint8_t)vf__unbcd(d[22]);
    e->wday = (uint8_t)vf__unbcd(d[23]);
    e->blocks = (uint16_t)(d[24] | d[25] << 8); e->hdr_off = (uint16_t)(d[26] | d[27] << 8);
    return e->blocks > 0 && e->blocks <= 256;
}
static inline void vf_dirent_build(const vf_dirent_t *e, uint8_t *d) {
    memset(d, 0, VF_DIRENT);
    d[0] = e->type; d[1] = e->copy; d[2] = (uint8_t)e->first; d[3] = (uint8_t)(e->first >> 8);
    memset(d + 4, ' ', 12); memcpy(d + 4, e->name, strnlen(e->name, 12));
    d[16] = vf__bcd(e->year / 100); d[17] = vf__bcd(e->year % 100); d[18] = vf__bcd(e->month); d[19] = vf__bcd(e->day);
    d[20] = vf__bcd(e->hour); d[21] = vf__bcd(e->min); d[22] = vf__bcd(e->sec); d[23] = vf__bcd(e->wday);
    d[24] = (uint8_t)e->blocks; d[25] = (uint8_t)(e->blocks >> 8); d[26] = (uint8_t)e->hdr_off; d[27] = (uint8_t)(e->hdr_off >> 8);
}

/* the VMU file name without trailing spaces or NULs */
static inline void vf_name(const vf_dirent_t *e, char *out, size_t cap) {
    size_t n = strnlen(e->name, 12);
    while (n && (e->name[n - 1] == ' ' || e->name[n - 1] == 0)) n--;
    if (n >= cap) n = cap - 1;
    memcpy(out, e->name, n); out[n] = 0;
}

/* a name that is safe as a file or folder name anywhere (cloud folders, FAT): A-Z 0-9 _ - . kept, the rest '_' */
static inline void vf_safe(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (; *in && o + 1 < cap; in++) {
        char c = *in;
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        out[o++] = ok ? c : '_';
    }
    if (!o && cap > 1) out[o++] = '_';
    out[o] = 0;
}

/* the description in the file's VMS header (the Dreamcast one, 32 bytes; the VMU one if empty) */
static inline void vf_desc(const uint8_t *data, size_t len, const vf_dirent_t *e, char *out, size_t cap) {
    size_t h = (size_t)e->hdr_off * VF_BLK;
    out[0] = 0;
    if (h + 48 > len || cap == 0) return;
    const uint8_t *p = data + h + 16; size_t n = 32;
    bool blank = true; for (size_t i = 0; i < 32; i++) if (p[i] > ' ') blank = false;
    if (blank) { p = data + h; n = 16; }
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < cap; i++) {
        uint8_t c = p[i];
        if (c == 0) break;
        out[o++] = (c >= 32 && c < 127) ? (char)c : '?';     /* Shift-JIS shows as ?: still tells saves apart */
    }
    while (o && out[o - 1] == ' ') o--;
    out[o] = 0;
}

/* .VMI for a .VMS called `res` (up to 8 characters, no extension) */
/* text into a fixed field, NUL-padded, not terminated when full (as the VMI's fields are) */
static inline void vf__field(uint8_t *dst, size_t n, const char *src) {
    size_t i = 0;
    for (; i < n && src[i]; i++) dst[i] = (uint8_t)src[i];
    for (; i < n; i++) dst[i] = 0;
}
static inline void vf_vmi_build(const vf_dirent_t *e, const char *res, const char *desc, const char *copyright,
                                uint32_t size, uint8_t *v) {
    memset(v, 0, VF_VMI);
    char r8[9] = { 0 }; vf__field((uint8_t *)r8, 8, res);
    const char *sega = "SEGA";
    for (int i = 0; i < 4; i++) v[i] = (uint8_t)(r8[i] & sega[i]);
    vf__field(v + 4, 32, desc ? desc : "");
    vf__field(v + 36, 32, copyright ? copyright : "DC-PicoLink");
    v[68] = (uint8_t)e->year; v[69] = (uint8_t)(e->year >> 8);
    v[70] = e->month; v[71] = e->day; v[72] = e->hour; v[73] = e->min; v[74] = e->sec; v[75] = e->wday;
    v[76] = 0; v[77] = 0;                       /* VMI version */
    v[78] = 1; v[79] = 0;                       /* file number */
    memcpy(v + 80, r8, 8);
    memset(v + 88, ' ', 12); memcpy(v + 88, e->name, strnlen(e->name, 12));
    uint16_t mode = (uint16_t)((e->type == 0xCC ? 2 : 0) | (e->copy == 0xFF ? 1 : 0));
    v[100] = (uint8_t)mode; v[101] = (uint8_t)(mode >> 8);
    v[104] = (uint8_t)size; v[105] = (uint8_t)(size >> 8); v[106] = (uint8_t)(size >> 16); v[107] = (uint8_t)(size >> 24);
}
/* a .VMI read back into a directory entry (first block unknown: 0); false = not a VMI */
static inline bool vf_vmi_parse(const uint8_t *v, size_t n, vf_dirent_t *e, uint32_t *size) {
    if (n < VF_VMI) return false;
    const char *sega = "SEGA";
    for (int i = 0; i < 4; i++) if (v[i] != (uint8_t)(v[80 + i] & sega[i])) return false;
    memset(e, 0, sizeof *e);
    uint16_t mode = (uint16_t)(v[100] | v[101] << 8);
    e->type = (mode & 2) ? 0xCC : 0x33; e->copy = (mode & 1) ? 0xFF : 0x00;
    memcpy(e->name, v + 88, 12); e->name[12] = 0;
    e->year = (uint16_t)(v[68] | v[69] << 8); e->month = v[70]; e->day = v[71];
    e->hour = v[72]; e->min = v[73]; e->sec = v[74]; e->wday = v[75];
    *size = (uint32_t)v[104] | (uint32_t)v[105] << 8 | (uint32_t)v[106] << 16 | (uint32_t)v[107] << 24;
    e->blocks = (uint16_t)((*size + VF_BLK - 1) / VF_BLK);
    e->hdr_off = e->type == 0xCC ? 1 : 0;
    return *size > 0 && *size <= 256u * VF_BLK;
}

/* .DCI: entry + the data with each 4-byte word reversed; out needs VF_DIRENT + blocks*512 */
static inline size_t vf_dci_build(const vf_dirent_t *e, const uint8_t *data, size_t len, uint8_t *out) {
    vf_dirent_build(e, out);
    size_t n = (size_t)e->blocks * VF_BLK;
    uint8_t *p = out + VF_DIRENT;
    memset(p, 0, n);
    memcpy(p, data, len < n ? len : n);
    for (size_t i = 0; i + 4 <= n; i += 4) { uint8_t a = p[i], b = p[i + 1]; p[i] = p[i + 3]; p[i + 1] = p[i + 2]; p[i + 2] = b; p[i + 3] = a; }
    return VF_DIRENT + n;
}
/* a .DCI back: entry and data (in place: data points into dci) */
static inline bool vf_dci_parse(uint8_t *dci, size_t n, vf_dirent_t *e, uint8_t **data, size_t *len) {
    if (n < VF_DIRENT + VF_BLK || !vf_dirent_parse(dci, e) || (size_t)e->blocks * VF_BLK + VF_DIRENT > n) return false;
    uint8_t *p = dci + VF_DIRENT; size_t k = (size_t)e->blocks * VF_BLK;
    for (size_t i = 0; i + 4 <= k; i += 4) { uint8_t a = p[i], b = p[i + 1]; p[i] = p[i + 3]; p[i + 1] = p[i + 2]; p[i + 2] = b; p[i + 3] = a; }
    *data = p; *len = k;
    return true;
}

/* a store key for a save: the VMU file name (unique per game and slot on a VMU) */
static inline void vf_key(const vf_dirent_t *e, char *out, size_t cap) {
    char n[13]; vf_name(e, n, sizeof n);
    vf_safe(n, out, cap);
}
/* an 8-character resource name for the .VMS (DOS-style tools want it short): the key's first 8 */
static inline void vf_res(const char *key, char *out9) {
    size_t n = strnlen(key, 8);
    memcpy(out9, key, n); out9[n] = 0;
}
