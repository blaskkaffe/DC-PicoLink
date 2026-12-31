/*
 * The summary on top of the session file (esp32/main/session.c): the session's text goes through once,
 * in pieces, and the counts of what went wrong, the Dreamcast's test results, the restarts and the
 * slowest save come out. Host-testable: tests/test_sesssum.c.
 *
 * A line is known by words in it, so a status line named here must keep them.
 * Needs <stdint.h>, <stdbool.h>, <string.h>, <stdio.h>.
 */
#pragma once

#define SM_LINE 200
#define SM_RES 12
static const struct { const char *what, *find; } sm_faults[] = {
    { "crash or power dip", "starting; reset: a CRASH" },
    { "crash or power dip", "starting; reset: BROWNOUT" },
    { "save not kept", "a save is NOT kept yet" },
    { "virtual SD card", "Virtual SD card: FAULT" },
    { "cloud copy", "Save backups: FAULT" },
    { "SD card in the slot", "SD card: removed or not answering" },
    { "link between the boards", "esp32 link: down" },
    { "Wi-Fi lost", "Wi-Fi: lost" },
    { "DCNet", "DCNet: could not connect" },
    { "DCNet", "DCNet: no access point" },
    { "DCNet", "DCNet: the access point ended" },
    { "low memory", "memory: PSRAM went down to" },
    { "low memory", "memory: internal RAM went down to" },
};
#define SM_NF (sizeof sm_faults / sizeof sm_faults[0])

typedef struct {
    char l[SM_LINE]; uint32_t ln;              /* the line so far; what is longer is left out */
    uint32_t restarts, nf[SM_NF], nres, slow_ms;
    char first[SM_NF][12];                     /* when it was first seen */
    char res[SM_RES][100];                     /* the newest results */
} sm_t;

static inline void sm__line(sm_t *s) {
    s->l[s->ln] = 0; s->ln = 0;
    const char *l = s->l;
    if (!strncmp(l, "---- the box started again", 26)) { s->restarts++; return; }
    const char *b = strstr(l, "] ");
    if (!b || (!strstr(l, " [esp32] ") && !strstr(l, " [cable] "))) return;    /* reports, serial bytes */
    if (!strncmp(b + 2, "  before: ", 10)) return;                              /* repeated after a crash */
    for (uint32_t i = 0; i < SM_NF; i++) if (strstr(b, sm_faults[i].find)) {
        if (!s->nf[i]++) { while (*l == ' ') l++; uint32_t k = 0; while (l[k] && l[k] != ' ' && k < sizeof s->first[i] - 1) { s->first[i][k] = l[k]; k++; } s->first[i][k] = 0; }
        return;
    }
    const char *r = strstr(b, "Dreamcast test report (");
    if (r) {
        r += 23;
        const char *e = strchr(r, ')'), *t = strstr(r, "received: ");
        if (e && t) snprintf(s->res[s->nres++ % SM_RES], sizeof s->res[0], "%.*s: %.80s", (int)(e - r), r, t + 10);
        return;
    }
    const char *k = strstr(b, "files kept, "), *m = k ? strrchr(k, '(') : NULL;
    if (m) { uint32_t v = 0; for (m++; *m >= '0' && *m <= '9'; m++) v = v * 10 + (uint32_t)(*m - '0'); if (v > s->slow_ms) s->slow_ms = v; }
}
static inline void sm_feed(sm_t *s, const char *p, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (p[i] == '\n') sm__line(s);
        else if (s->ln < SM_LINE - 1) s->l[s->ln++] = p[i] ? p[i] : ' ';
    }
}
/* the text; returns its length (at most cap - 1) */
static inline size_t sm_text(sm_t *s, char *o, size_t cap) {
    size_t k = 0;
#define SM_P(...) do { if (k < cap) k += (size_t)snprintf(o + k, cap - k, __VA_ARGS__); } while (0)
    if (s->ln) sm__line(s);
    uint32_t n = s->nres < SM_RES ? s->nres : SM_RES;
    if (n) SM_P("Dreamcast tests:\n");
    for (uint32_t i = s->nres - n; i < s->nres; i++) SM_P("  %s\n", s->res[i % SM_RES]);
    bool any = false;
    for (uint32_t i = 0; i < SM_NF; i++) if (s->nf[i]) {
        if (!any) SM_P("Faults:\n");
        any = true;
        SM_P("  %s: %lu, first at %s s (\"%s\")\n", sm_faults[i].what, (unsigned long)s->nf[i], s->first[i], sm_faults[i].find);
    }
    if (!any) SM_P("Faults: none of the known kinds\n");
    SM_P("Restarts of the box in this log: %lu\n", (unsigned long)s->restarts);
    if (s->slow_ms) SM_P("Slowest save to flash: %lu ms\n", (unsigned long)s->slow_ms);
#undef SM_P
    return k < cap ? k : cap - 1;
}
