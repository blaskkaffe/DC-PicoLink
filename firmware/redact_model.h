/* Personal data out of shared logs (host-compilable).
 *
 * Logs are shared to improve the project; they must not carry what points at a person: the home
 * Wi-Fi's name, the public address, the box's own IDs (the DCNow! id, the MAC-based names). The box
 * gives its list of such words (redact_words in privacy.c); every one is replaced wherever it shows,
 * and every MAC address keeps its first half only. On by default; a setting turns it off.
 * rd_apply works in place on a buffer that may grow (a replacement can be longer).
 */
#pragma once
#include <stddef.h>
#include <string.h>
#include <ctype.h>
#include <stdbool.h>

#define RD_MAX 12
typedef struct { const char *find[RD_MAX]; const char *with[RD_MAX]; int n; } rd_t;

static inline void rd_add(rd_t *r, const char *find, const char *with) {
    if (r->n < RD_MAX && find && strlen(find) >= 3) { r->find[r->n] = find; r->with[r->n] = with; r->n++; }
}
/* the longest word: a chunked stream keeps this many bytes back so no word is cut between chunks */
static inline size_t rd_keep(const rd_t *r) { size_t m = 17; for (int i = 0; i < r->n; i++) if (strlen(r->find[i]) > m) m = strlen(r->find[i]); return m; }

static inline bool rd__hex(char c) { return isxdigit((unsigned char)c) != 0; }
/* aa:bb:cc:dd:ee:ff at p (also with '-') */
static inline bool rd__mac(const char *p, size_t left) {
    if (left < 17) return false;
    for (int i = 0; i < 17; i++) {
        if (i % 3 == 2) { if (p[i] != ':' && p[i] != '-') return false; }
        else if (!rd__hex(p[i])) return false;
    }
    return left == 17 || !rd__hex(p[17]);
}
/* returns the new length (at most cap - 1; the end is cut if the buffer is too small) */
static inline size_t rd_apply(const rd_t *r, char *b, size_t n, size_t cap) {
    for (size_t i = 0; i < n; ) {
        if (rd__mac(b + i, n - i) && (i == 0 || !rd__hex(b[i - 1]))) { memcpy(b + i + 9, "xx:xx:xx", 8); i += 17; continue; }
        bool hit = false;
        for (int k = 0; k < r->n && !hit; k++) {
            size_t fl = strlen(r->find[k]), wl = strlen(r->with[k]);
            if (fl > n - i || memcmp(b + i, r->find[k], fl)) continue;
            if (n - fl + wl >= cap) { n = i; break; }                 /* no room: cut here */
            memmove(b + i + wl, b + i + fl, n - i - fl);
            memcpy(b + i, r->with[k], wl);
            n = n - fl + wl; i += wl; hit = true;
        }
        if (!hit) i++;
    }
    b[n < cap ? n : cap - 1] = 0;
    return n < cap ? n : cap - 1;
}
