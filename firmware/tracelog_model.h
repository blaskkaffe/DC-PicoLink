/*
 * The traffic log (esp32/main/tracelog.c): every packet between the Dreamcast and this box, kept
 * in a ring in memory, shown as one line each on the page and written as a pcapng file (opens in
 * Wireshark) for download and to the SD card. Host-compilable; test: firmware/tests/test_tracelog.c.
 *
 * What is kept:
 *   - PPP frames on serial and modem calls, decoded from the bytes both ways (HDLC: flags,
 *     escapes, FCS checked and removed; a bad FCS is kept and marked), as LINKTYPE_PPP_WITH_DIR;
 *   - the bytes outside PPP frames (AT commands and the answers, noise) as text records;
 *   - optionally every serial byte as it went over the wire ("raw"), for framing faults;
 *   - Ethernet frames on the cable's W5500 network and the wired port (BBA).
 * Records are whole: the oldest go when the ring is full. Each record has a number (idx) that
 * only grows, so a reader (the page, the file writer) can go on from where it was and see what it
 * missed.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include "ethtrace_model.h"

enum { TL_IF_SERIAL, TL_IF_MODEM, TL_IF_PPP, TL_IF_W5500, TL_IF_BBA, TL_IF_TEXT, TL_IFS };
#define TL_FROM_DC   0x01u      /* else: to the Dreamcast */
#define TL_BAD_FCS   0x02u      /* a PPP frame whose FCS did not match */
#define TL_MODEM     0x04u      /* PPP / text: on a USB modem call (else the cable's serial port) */
#define TL_CUT       0x08u      /* longer than TL_SNAP: the rest is not kept */
#define TL_SNAP      1600u      /* bytes kept per record */
#define TL_RAW_MAX   256u       /* raw serial bytes are joined into one record up to this many */
#define TL_JOIN_US   20000u     /* ... while they follow within this time, in the same direction */
#define TL_HDR       16u

typedef struct {
    uint32_t idx;               /* record number */
    uint64_t t_us;              /* time (microseconds since 1970 on the box; any clock in tests) */
    uint16_t len;               /* bytes kept */
    uint8_t  ifc, flags;
} tl_rec_t;

typedef struct {                /* HDLC decoder for one direction */
    uint8_t buf[TL_SNAP + 2];
    uint16_t n;
    bool in, esc, over;
    uint16_t fcs;
    uint64_t t0;                /* time of the frame's first byte */
} tl_dec_t;

typedef struct {
    uint8_t *b; uint64_t cap;   /* the ring */
    uint64_t head, tail;        /* byte positions: [head, tail) is in use */
    uint32_t first, next;       /* record numbers in the ring: [first, next) */
    uint64_t last_pos;          /* the newest record (for joining raw bytes) */
    bool last_ok;
    bool raw;                   /* keep every serial byte too */
    tl_dec_t dec[2];            /* [1] from the Dreamcast, [0] to it */
    uint8_t dec_mode;           /* TL_MODEM or 0: which call the decoders belong to */
    uint32_t evicted;           /* records that went to make room */
    uint64_t bytes_in;          /* bytes recorded in all */
    uint32_t frames, fcs_bad;
} tlog_t;

static inline void tlog_init(tlog_t *t, uint8_t *buf, uint32_t cap) {
    memset(t, 0, sizeof *t);
    t->b = buf; t->cap = cap;
}

/* ---- ring helpers (positions wrap modulo cap) ---- */
static inline void tl_put(tlog_t *t, uint64_t pos, const void *src, uint32_t n) {
    const uint8_t *s = src;
    uint64_t o = pos % t->cap;
    uint32_t a = (uint32_t)(t->cap - o < n ? t->cap - o : n);
    memcpy(t->b + o, s, a);
    if (a < n) memcpy(t->b, s + a, n - a);
}
static inline void tl_getb(const tlog_t *t, uint64_t pos, void *dst, uint32_t n) {
    uint8_t *d = dst;
    uint64_t o = pos % t->cap;
    uint32_t a = (uint32_t)(t->cap - o < n ? t->cap - o : n);
    memcpy(d, t->b + o, a);
    if (a < n) memcpy(d + a, t->b, n - a);
}
static inline void tl_hdr_put(tlog_t *t, uint64_t pos, const tl_rec_t *r) {
    uint8_t h[TL_HDR];
    memcpy(h, &r->idx, 4); memcpy(h + 4, &r->t_us, 8);
    memcpy(h + 12, &r->len, 2); h[14] = r->ifc; h[15] = r->flags;
    tl_put(t, pos, h, TL_HDR);
}
static inline void tl_hdr_get(const tlog_t *t, uint64_t pos, tl_rec_t *r) {
    uint8_t h[TL_HDR];
    tl_getb(t, pos, h, TL_HDR);
    memcpy(&r->idx, h, 4); memcpy(&r->t_us, h + 4, 8);
    memcpy(&r->len, h + 12, 2); r->ifc = h[14]; r->flags = h[15];
}
static inline void tl_drop_oldest(tlog_t *t) {
    tl_rec_t r;
    tl_hdr_get(t, t->head, &r);
    if (t->last_ok && t->last_pos == t->head) t->last_ok = false;
    t->head += TL_HDR + r.len;
    t->first = r.idx + 1;
    t->evicted++;
}
static inline bool tl_room(tlog_t *t, uint32_t need) {
    if (need > t->cap) return false;
    while (t->cap - (t->tail - t->head) < need) tl_drop_oldest(t);
    return true;
}

/* one record; false when the ring is too small for it */
static inline bool tlog_add(tlog_t *t, uint8_t ifc, uint8_t flags, uint64_t t_us, const uint8_t *p, size_t n) {
    if (!t->b) return false;
    if (n > TL_SNAP) { n = TL_SNAP; flags |= TL_CUT; }
    if (!tl_room(t, TL_HDR + (uint32_t)n)) return false;
    tl_rec_t r = { .idx = t->next++, .t_us = t_us, .len = (uint16_t)n, .ifc = ifc, .flags = flags };
    t->last_pos = t->tail; t->last_ok = true;
    tl_hdr_put(t, t->tail, &r);
    tl_put(t, t->tail + TL_HDR, p, (uint32_t)n);
    t->tail += TL_HDR + n;
    t->bytes_in += n;
    return true;
}

/* bytes joined to the newest record when it is the same kind, direction and close in time */
static inline void tl_join(tlog_t *t, uint8_t ifc, uint8_t flags, uint64_t t_us, const uint8_t *p, size_t n) {
    while (n) {
        if (t->last_ok) {
            tl_rec_t r; tl_hdr_get(t, t->last_pos, &r);
            if (r.ifc == ifc && r.flags == flags && t_us - r.t_us < TL_JOIN_US && r.len < TL_RAW_MAX
                && t->last_pos + TL_HDR + r.len == t->tail) {
                uint32_t k = TL_RAW_MAX - r.len; if (k > n) k = (uint32_t)n;
                if (tl_room(t, k) && t->last_ok) {   /* making room may have dropped this very record */
                    tl_put(t, t->tail, p, k);
                    t->tail += k; r.len = (uint16_t)(r.len + k);
                    tl_hdr_put(t, t->last_pos, &r);
                    t->bytes_in += k;
                    p += k; n -= k;
                    continue;
                }
            }
        }
        size_t k = n < TL_RAW_MAX ? n : TL_RAW_MAX;
        tlog_add(t, ifc, flags, t_us, p, k);
        p += k; n -= k;
    }
}

/* ---- PPP frames out of serial bytes ---- */
static inline uint16_t tl_fcs16(uint16_t f, uint8_t c) {
    f ^= c;
    for (int i = 0; i < 8; i++) f = (f & 1) ? (uint16_t)((f >> 1) ^ 0x8408) : (uint16_t)(f >> 1);
    return f;
}

static inline void tl_frame_end(tlog_t *t, tl_dec_t *d, uint8_t flags) {
    if (d->n >= 4 && !d->over) {
        uint8_t f = flags;
        if (d->fcs != 0xF0B8) { f |= TL_BAD_FCS; t->fcs_bad++; }
        t->frames++;
        tlog_add(t, TL_IF_PPP, f, d->t0, d->buf, (size_t)d->n - 2);    /* without the FCS */
    } else if (d->over) {
        t->frames++;
        tlog_add(t, TL_IF_PPP, flags | TL_CUT, d->t0, d->buf, d->n);
    }
    d->n = 0; d->esc = d->over = false; d->fcs = 0xFFFF;
}

/* serial bytes (cable port, or a USB modem call when modem): decoded frames, and the bytes outside
   frames as text; with raw on, every byte as it went too */
static inline void tlog_serial(tlog_t *t, bool modem, bool from_dc, uint64_t t_us, const uint8_t *p, size_t n) {
    if (!t->b || !n) return;
    uint8_t fl = (uint8_t)((from_dc ? TL_FROM_DC : 0) | (modem ? TL_MODEM : 0));
    if (t->raw) tl_join(t, modem ? TL_IF_MODEM : TL_IF_SERIAL, from_dc ? TL_FROM_DC : 0, t_us, p, n);
    if ((uint8_t)(modem ? TL_MODEM : 0) != t->dec_mode) {          /* another call: start clean */
        memset(t->dec, 0, sizeof t->dec);
        t->dec_mode = modem ? TL_MODEM : 0;
    }
    tl_dec_t *d = &t->dec[from_dc ? 1 : 0];
    size_t text0 = 0; bool text = false;                    /* a run of bytes outside frames */
    for (size_t i = 0; i < n; i++) {
        uint8_t c = p[i];
        if (c == 0x7E) {
            if (text) { if (!t->raw) tl_join(t, TL_IF_TEXT, fl, t_us, p + text0, i - text0); text = false; }
            if (d->in && (d->n || d->over)) tl_frame_end(t, d, fl);
            d->in = true; d->n = 0; d->esc = d->over = false; d->fcs = 0xFFFF; d->t0 = t_us;
            continue;
        }
        if (!d->in) {
            if (!text) { text = true; text0 = i; }
            continue;
        }
        if (c == 0x7D) { d->esc = true; continue; }
        if (d->esc) { c ^= 0x20; d->esc = false; }
        if (d->n == 0) d->t0 = t_us;
        d->fcs = tl_fcs16(d->fcs, c);
        if (d->n < sizeof d->buf) d->buf[d->n++] = c; else d->over = true;
    }
    if (text && !t->raw) tl_join(t, TL_IF_TEXT, fl, t_us, p + text0, n - text0);
}

/* the call ended: what was not a whole frame is left, the next bytes start outside a frame */
static inline void tlog_serial_reset(tlog_t *t) { memset(t->dec, 0, sizeof t->dec); }

/* ---- reading back ---- */
typedef struct { uint32_t idx; uint64_t pos; bool pos_ok; } tl_cur_t;   /* a reader's place: start with {0} */

/* the record at the reader's place, or the oldest after it when that one is gone; the place moves
   on past it. false when there is none yet. Copies at most cap bytes of its data. The newest
   record waits while bytes may still be joined to it (until TL_JOIN_US after now_us; 0 = take it). */
static inline bool tlog_next(const tlog_t *t, tl_cur_t *c, tl_rec_t *r, uint8_t *data, size_t cap, uint64_t now_us) {
    if (!t->b || t->first == t->next) return false;
    if ((int32_t)(c->idx - t->first) <= 0) { c->idx = t->first; c->pos = t->head; c->pos_ok = true; }
    if ((int32_t)(c->idx - t->next) >= 0) return false;
    if (c->pos_ok && c->pos >= t->head && c->pos < t->tail) {
        tl_hdr_get(t, c->pos, r);
        if (r->idx != c->idx) c->pos_ok = false;
    } else c->pos_ok = false;
    if (!c->pos_ok) {                                   /* walk from the oldest */
        uint64_t pos = t->head;
        for (;;) { tl_hdr_get(t, pos, r); if (r->idx == c->idx) break; pos += TL_HDR + r->len; }
        c->pos = pos;
    }
    if (now_us && r->idx + 1 == t->next && (r->ifc == TL_IF_SERIAL || r->ifc == TL_IF_MODEM || r->ifc == TL_IF_TEXT)
        && r->len < TL_RAW_MAX && now_us - r->t_us < TL_JOIN_US) return false;
    size_t k = r->len < cap ? r->len : cap;
    tl_getb(t, c->pos + TL_HDR, data, (uint32_t)k);
    c->pos += TL_HDR + r->len; c->idx++; c->pos_ok = true;
    return true;
}

/* ---- pcapng ---- */
static inline size_t tl_le32(uint8_t *o, uint32_t v) { o[0] = (uint8_t)v; o[1] = (uint8_t)(v >> 8); o[2] = (uint8_t)(v >> 16); o[3] = (uint8_t)(v >> 24); return 4; }
static inline size_t tl_le16(uint8_t *o, uint16_t v) { o[0] = (uint8_t)v; o[1] = (uint8_t)(v >> 8); return 2; }
static inline size_t tl_opt(uint8_t *o, uint16_t code, const void *v, uint16_t len) {
    size_t k = tl_le16(o, code); k += tl_le16(o + k, len);
    memcpy(o + k, v, len); k += len;
    while (k & 3) o[k++] = 0;
    return k;
}

static inline const char *tl_if_name(int i) {
    static const char *const n[TL_IFS] = { "serial (every byte, cable port)", "usb-modem (every byte)", "ppp",
                                           "w5500 (cable network)", "bba (wired port)", "outside ppp frames (AT commands)" };
    return i >= 0 && i < TL_IFS ? n[i] : "?";
}
static inline uint16_t tl_linktype(int i) {
    switch (i) {
    case TL_IF_PPP: return 204;                       /* LINKTYPE_PPP_WITH_DIR */
    case TL_IF_W5500: case TL_IF_BBA: return 1;       /* LINKTYPE_ETHERNET */
    case TL_IF_MODEM: return 148;                     /* LINKTYPE_USER1 */
    case TL_IF_TEXT: return 149;                      /* LINKTYPE_USER2 */
    default: return 147;                              /* LINKTYPE_USER0 */
    }
}

/* the file's start: section header and one interface per kind; out needs 512 bytes */
static inline size_t tlog_pcapng_head(uint8_t *o, const char *app) {
    size_t k = 0;
    uint8_t opt[160]; size_t ol = tl_opt(opt, 4, app, (uint16_t)strlen(app));     /* shb_userappl */
    ol += tl_le32(opt + ol, 0);                                                       /* opt_endofopt */
    uint32_t len = (uint32_t)(28 + ol);
    k += tl_le32(o + k, 0x0A0D0D0A); k += tl_le32(o + k, len); k += tl_le32(o + k, 0x1A2B3C4D);
    k += tl_le16(o + k, 1); k += tl_le16(o + k, 0);
    k += tl_le32(o + k, 0xFFFFFFFF); k += tl_le32(o + k, 0xFFFFFFFF);                 /* section length unknown */
    memcpy(o + k, opt, ol); k += ol;
    k += tl_le32(o + k, len);
    for (int i = 0; i < TL_IFS; i++) {
        ol = tl_opt(opt, 2, tl_if_name(i), (uint16_t)strlen(tl_if_name(i)));        /* if_name */
        ol += tl_le32(opt + ol, 0);
        len = (uint32_t)(20 + ol);
        k += tl_le32(o + k, 1); k += tl_le32(o + k, len);
        k += tl_le16(o + k, tl_linktype(i)); k += tl_le16(o + k, 0);
        k += tl_le32(o + k, 0);                                                       /* snaplen: none */
        memcpy(o + k, opt, ol); k += ol;
        k += tl_le32(o + k, len);
    }
    return k;
}

/* one record as an Enhanced Packet Block; out needs TL_SNAP + 64 bytes */
static inline size_t tlog_pcapng_epb(uint8_t *o, const tl_rec_t *r, const uint8_t *data) {
    size_t dl = r->len + (r->ifc == TL_IF_PPP ? 1u : 0u);
    size_t pad = (4 - (dl & 3)) & 3;
    uint32_t flags = (r->flags & TL_FROM_DC) ? 1u : 2u;                               /* inbound / outbound */
    if (r->flags & TL_BAD_FCS) flags |= 1u << 24;                                     /* CRC error */
    uint8_t fl[4]; tl_le32(fl, flags);
    uint8_t opt[32]; size_t ol = tl_opt(opt, 2, fl, 4);                              /* epb_flags */
    ol += tl_le32(opt + ol, 0);
    uint32_t len = (uint32_t)(32 + dl + pad + ol);
    size_t k = 0;
    k += tl_le32(o + k, 6); k += tl_le32(o + k, len);
    k += tl_le32(o + k, r->ifc);
    k += tl_le32(o + k, (uint32_t)(r->t_us >> 32)); k += tl_le32(o + k, (uint32_t)r->t_us);
    k += tl_le32(o + k, (uint32_t)dl);
    k += tl_le32(o + k, (uint32_t)dl + ((r->flags & TL_CUT) ? 1u : 0u));             /* original length: "more" when cut */
    if (r->ifc == TL_IF_PPP) o[k++] = (r->flags & TL_FROM_DC) ? 0 : 1;               /* 0 = received by this box */
    memcpy(o + k, data, r->len); k += r->len;
    while (pad--) o[k++] = 0;
    memcpy(o + k, opt, ol); k += ol;
    k += tl_le32(o + k, len);
    return k;
}

/* ---- one line per record, for the page ---- */
static inline unsigned tl_be16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }

static inline size_t tl_ppp_line(const uint8_t *p, size_t n, char *o, size_t cap) {
    size_t i = 0;
    if (n >= 2 && p[0] == 0xFF && p[1] == 0x03) i = 2;
    if (i >= n) return (size_t)snprintf(o, cap, "empty frame");
    unsigned proto;
    if (p[i] & 1) proto = p[i++];                         /* compressed protocol field */
    else if (i + 1 < n) { proto = tl_be16(p + i); i += 2; }
    else return (size_t)snprintf(o, cap, "short frame");
    const uint8_t *q = p + i; size_t m = n - i;
    if (proto == 0x21) {
        uint8_t f[14 + TL_SNAP] = { 0 };
        f[12] = 0x08; f[13] = 0x00;
        if (m > TL_SNAP) m = TL_SNAP;
        memcpy(f + 14, q, m);
        return ethtrace_line(f, 14 + m, o, cap);
    }
    const char *pn = proto == 0xC021 ? "LCP" : proto == 0x8021 ? "IPCP" : proto == 0xC023 ? "PAP" : proto == 0xC223 ? "CHAP"
                   : proto == 0x80FD ? "CCP" : proto == 0x2D ? "VJ compressed TCP" : proto == 0x2F ? "VJ TCP" : NULL;
    if (!pn) return (size_t)snprintf(o, cap, "PPP protocol %04x, %u bytes", proto, (unsigned)m);
    if ((proto == 0xC021 || proto == 0x8021 || proto == 0x80FD) && m >= 4) {
        static const char *const cn[] = { "?", "Configure-Request", "Configure-Ack", "Configure-Nak", "Configure-Reject",
                                          "Terminate-Request", "Terminate-Ack", "Code-Reject", "Protocol-Reject",
                                          "Echo-Request", "Echo-Reply", "Discard-Request" };
        unsigned code = q[0];
        size_t k = (size_t)snprintf(o, cap, "%s %s id %u", pn, code < 12 ? cn[code] : "?", q[1]);
        if (proto == 0x8021 && code >= 1 && code <= 4) {             /* IPCP: the addresses asked/given */
            size_t ln = tl_be16(q + 2); if (ln > m) ln = m;
            for (size_t j = 4; j + 2 <= ln && k < cap; ) {
                uint8_t ty = q[j], l = q[j + 1];
                if (l < 2 || j + l > ln) break;
                if ((ty == 3 || ty == 129 || ty == 131) && l == 6)
                    k += (size_t)snprintf(o + k, cap - k, " %s %u.%u.%u.%u", ty == 3 ? "addr" : ty == 129 ? "dns" : "dns2",
                                          q[j + 2], q[j + 3], q[j + 4], q[j + 5]);
                j += l;
            }
        }
        return k < cap ? k : cap - 1;
    }
    return (size_t)snprintf(o, cap, "%s, %u bytes", pn, (unsigned)m);
}

/* "  12.345 ppp DC> UDP ..." (time in seconds since the box started, from start_us) */
static inline size_t tlog_line(const tl_rec_t *r, const uint8_t *data, uint64_t start_us, char *o, size_t cap) {
    if (!cap) return 0;
    uint64_t rel = r->t_us >= start_us ? r->t_us - start_us : 0;
    static const char *const kn[TL_IFS] = { "serial", "modem", "ppp", "w5500", "bba", "text" };
    const char *dir = (r->flags & TL_FROM_DC) ? "DC>" : ">DC";
    size_t k = (size_t)snprintf(o, cap, "%8lu.%03lu %s%s %s ", (unsigned long)(rel / 1000000u), (unsigned long)(rel / 1000u % 1000u),
                                r->ifc == TL_IF_PPP && (r->flags & TL_MODEM) ? "modem-" : "", r->ifc < TL_IFS ? kn[r->ifc] : "?", dir);
    if (k >= cap) return cap - 1;
    char *e = o + k; size_t ec = cap - k;
    size_t w;
    if (r->ifc == TL_IF_PPP) {
        w = tl_ppp_line(data, r->len, e, ec);
        if (r->flags & TL_BAD_FCS) { size_t z = strlen(e); w = z + (size_t)snprintf(e + z, ec - z, " (BAD FCS)"); }
    } else if (r->ifc == TL_IF_W5500 || r->ifc == TL_IF_BBA) w = ethtrace_line(data, r->len, e, ec);
    else {                                                 /* bytes: printable as text, the rest as \xNN */
        w = 0;
        size_t odd = 0;                                    /* raw bytes: as text unless mostly binary (PPP) */
        for (size_t i = 0; i < r->len; i++) if ((data[i] < 32 || data[i] >= 127) && data[i] != '\r' && data[i] != '\n') odd++;
        bool hex = r->ifc != TL_IF_TEXT && odd * 2 > r->len;
        for (size_t i = 0; i < r->len && w + 5 < ec; i++) {
            uint8_t c = data[i];
            if (hex) w += (size_t)snprintf(e + w, ec - w, "%02x", c);
            else if (c >= 32 && c < 127 && c != '\\') e[w++] = (char)c;
            else if (c == '\r') { e[w++] = '\\'; e[w++] = 'r'; }
            else if (c == '\n') { e[w++] = '\\'; e[w++] = 'n'; }
            else w += (size_t)snprintf(e + w, ec - w, "\\x%02x", c);
        }
        if (w < ec) e[w] = 0;
    }
    if (r->flags & TL_CUT) { size_t z = strlen(e); if (z + 6 < ec) memcpy(e + z, " (cut)", 7); }
    return strlen(o);
}
