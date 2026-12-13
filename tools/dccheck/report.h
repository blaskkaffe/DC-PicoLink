/*
 * dccheck's results, report text and QR code: no KOS here, so the host test (test_report.c)
 * builds exactly what the Dreamcast shows and sends.
 *
 * Every check adds one result: a short name, PASS / FAIL / SKIP / INFO and a value. The QR code
 * holds the summary (one line per result, made to fit a QR code of version <= REP_QR_MAXVER);
 * the full report (summary + every log line) goes to the box's web page (POST /api/dclog) and,
 * when an SD card is there, to /sd/DCCHECK.TXT.
 */
#pragma once
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "qrcodegen.h"

#define REP_MAX_RES   64
#define REP_LOG_MAX   20000         /* a speed run at every serial rate logs ~15 KB; the box keeps 24 KB */
#define REP_QR_MAXVER 30            /* 137 x 137 modules: 3 px each on a 480-line screen */
#define REP_QR_EASYVER 20           /* 97 x 97: 4 px each */

typedef struct { char name[20]; char st; char val[72]; } rep_res_t;   /* st: P F S I */
typedef struct {
    rep_res_t r[REP_MAX_RES]; int n;
    int pass, fail, skip;
    char log[REP_LOG_MAX]; size_t logn;
    char head[96];                                   /* "dccheck <build> path=<path>" */
} rep_t;

static inline void rep_init(rep_t *p, const char *build, const char *path) {
    memset(p, 0, sizeof *p);
    snprintf(p->head, sizeof p->head, "dccheck %s path=%s", build, path);
}

static inline void rep_logv(rep_t *p, const char *fmt, va_list a) {
    if (p->logn >= REP_LOG_MAX - 2) return;
    size_t avail = REP_LOG_MAX - 2 - p->logn;            /* room for the newline and the 0 */
    int k = vsnprintf(p->log + p->logn, avail + 1, fmt, a);
    if (k < 0) return;
    p->logn += (size_t)k < avail ? (size_t)k : avail;
    if (p->logn && p->log[p->logn - 1] != '\n') p->log[p->logn++] = '\n';
    p->log[p->logn] = 0;
}
static inline void rep_log(rep_t *p, const char *fmt, ...) { va_list a; va_start(a, fmt); rep_logv(p, fmt, a); va_end(a); }

/* one result; also logged */
static inline void rep_add(rep_t *p, const char *name, char st, const char *fmt, ...) {
    if (p->n >= REP_MAX_RES) return;
    rep_res_t *r = &p->r[p->n++];
    snprintf(r->name, sizeof r->name, "%s", name);
    r->st = st;
    va_list a; va_start(a, fmt); vsnprintf(r->val, sizeof r->val, fmt, a); va_end(a);
    for (char *c = r->val; *c; c++) if (*c == '\n' || *c == '\r') *c = ' ';
    if (st == 'P') p->pass++; else if (st == 'F') p->fail++; else if (st == 'S') p->skip++;
    rep_log(p, "%s %-18s %s", st == 'P' ? "PASS" : st == 'F' ? "FAIL" : st == 'S' ? "SKIP" : "INFO", r->name, r->val);
}

/* the summary: "RESULT pass=.. fail=.. skip=..", the head, then "name S value" per result;
   with short=true the values are cut so it fits a QR code */
static inline size_t rep_summary(const rep_t *p, char *out, size_t cap, int val_max) {
    size_t o = (size_t)snprintf(out, cap, "RESULT pass=%d fail=%d skip=%d\n%s\n", p->pass, p->fail, p->skip, p->head);
    for (int i = 0; i < p->n && o < cap; i++) {
        const rep_res_t *r = &p->r[i];
        int k = snprintf(out + o, cap - o, "%s %c %.*s\n", r->name, r->st, val_max, r->val);
        if (k < 0) break;
        o += (size_t)k < cap - o ? (size_t)k : cap - o - 1;
    }
    return o;
}

/* the QR code of the summary: shorter values until it fits (qr must hold
   qrcodegen_BUFFER_LEN_FOR_VERSION(REP_QR_MAXVER) bytes). true = qr holds it */
static inline bool rep_qr(const rep_t *p, uint8_t *qr, uint8_t *tmp, char *text, size_t cap) {
    /* small first (4+ px per module: easier for a phone pointed at a TV), shorter values before a
       bigger code; the full values are on the page anyway */
    static const int cut[] = { 72, 40, 24, 12, 0 };
    static const int ver[] = { REP_QR_EASYVER, REP_QR_MAXVER };
    for (unsigned v = 0; v < 2; v++)
        for (unsigned i = 0; i < sizeof cut / sizeof cut[0]; i++) {
            rep_summary(p, text, cap, cut[i]);
            if (qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_LOW, 1, ver[v], qrcodegen_Mask_AUTO, true)) return true;
        }
    return false;
}

/* the full text for the web page / SD card */
static inline size_t rep_full(const rep_t *p, char *out, size_t cap) {
    size_t o = rep_summary(p, out, cap, 72);
    if (o + 32 < cap) o += (size_t)snprintf(out + o, cap - o, "---- log ----\n");
    size_t k = p->logn < cap - o - 1 ? p->logn : cap - o - 1;
    memcpy(out + o, p->log, k); o += k; out[o] = 0;
    return o;
}

/* draw a QR code into a 16-bit framebuffer: black modules on a white field with a 4-module
   quiet zone; scale px per module. Returns the width drawn. */
static inline int rep_qr_draw(const uint8_t *qr, uint16_t *fb, int stride, int x0, int y0, int scale) {
    int n = qrcodegen_getSize(qr), w = (n + 8) * scale;
    for (int y = 0; y < w; y++)
        for (int x = 0; x < w; x++) {
            int mx = x / scale - 4, my = y / scale - 4;
            bool dark = mx >= 0 && my >= 0 && mx < n && my < n && qrcodegen_getModule(qr, mx, my);
            fb[(y0 + y) * stride + x0 + x] = dark ? 0x0000 : 0xFFFF;
        }
    return w;
}
