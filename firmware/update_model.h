/*
 * Online update (esp32/main/update.c): what GitHub offers, out of its answers. Host-compilable;
 * test: firmware/tests/test_update.c.
 *
 * Two places to look:
 *   release  https://api.github.com/repos/<repo>/releases/latest: "tag_name" and the assets'
 *            "browser_download_url" (the one ending -esp32.bin, the one ending -rp2040.uf2)
 *   test     the ci-binaries branch's latest.json (CI writes it with every published build):
 *            {"version":..,"esp32":"<path>","cable":"<path>","branch":..,"commit":..,"date":..}
 * Only a few keys are needed, so a small search is enough (no JSON library): a key's string value,
 * with the escapes GitHub uses (\" \\ \/ \uXXXX dropped to '?').
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#define UPD_REPO        "blaskkaffe/DC-PicoLink"
#define UPD_RELEASE_URL "https://api.github.com/repos/" UPD_REPO "/releases/latest"
#define UPD_TEST_BASE   "https://raw.githubusercontent.com/" UPD_REPO "/ci-binaries/"
#define UPD_TEST_URL    UPD_TEST_BASE "latest.json"

typedef struct {
    char ver[48];
    char esp_url[240], cable_url[240];
    char date[24], branch[32];
} upd_offer_t;

/* the string value of "key" from p (searching from p), into out; the end of it, NULL = none */
static inline const char *upd_str(const char *p, const char *end, const char *key, char *out, size_t cap) {
    char k[48]; int kn = snprintf(k, sizeof k, "\"%s\"", key);
    if (cap) out[0] = 0;
    for (const char *s = p; s && s < end; ) {
        const char *f = NULL;
        for (const char *q = s; q + kn <= end; q++) if (!memcmp(q, k, (size_t)kn)) { f = q; break; }
        if (!f) return NULL;
        const char *q = f + kn;
        while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
        if (q >= end || *q != ':') { s = f + kn; continue; }
        q++;
        while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
        if (q >= end || *q != '"') { s = f + kn; continue; }      /* not a string (null, a number): look on */
        q++;
        size_t o = 0;
        while (q < end && *q != '"') {
            char c = *q++;
            if (c == '\\' && q < end) {
                char e = *q++;
                if (e == 'u') { q += 4; c = '?'; }
                else c = e == 'n' ? '\n' : e == 't' ? '\t' : e;
            }
            if (o + 1 < cap) out[o++] = c;
        }
        if (cap) out[o] = 0;
        return q < end ? q + 1 : NULL;
    }
    return NULL;
}

static inline bool upd_ends(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}

/* GitHub's latest release; NULL = found, else why not */
static inline const char *upd_parse_release(const char *j, size_t n, upd_offer_t *o) {
    memset(o, 0, sizeof *o);
    const char *end = j + n;
    if (!upd_str(j, end, "tag_name", o->ver, sizeof o->ver) || !o->ver[0]) return "no release on GitHub yet";
    char d[32];
    if (upd_str(j, end, "published_at", d, sizeof d)) snprintf(o->date, sizeof o->date, "%.10s", d);
    snprintf(o->branch, sizeof o->branch, "release");
    char u[240];
    for (const char *p = j; p && p < end; ) {
        p = upd_str(p, end, "browser_download_url", u, sizeof u);
        if (!p) break;
        if (upd_ends(u, "-esp32.bin")) snprintf(o->esp_url, sizeof o->esp_url, "%s", u);
        else if (upd_ends(u, "-rp2040.uf2")) snprintf(o->cable_url, sizeof o->cable_url, "%s", u);
    }
    if (!o->esp_url[0] || !o->cable_url[0]) return "the release has no firmware files (yet: CI adds them about 15 minutes after it is made)";
    return NULL;
}

/* the test builds' latest.json */
static inline const char *upd_parse_test(const char *j, size_t n, upd_offer_t *o) {
    memset(o, 0, sizeof *o);
    const char *end = j + n;
    char e[160], c[160];
    if (!upd_str(j, end, "version", o->ver, sizeof o->ver) || !o->ver[0]) return "no test build published";
    if (!upd_str(j, end, "esp32", e, sizeof e) || !upd_str(j, end, "cable", c, sizeof c) || !e[0] || !c[0]) return "the test build list has no firmware files";
    snprintf(o->esp_url, sizeof o->esp_url, "%s%s", UPD_TEST_BASE, e);
    snprintf(o->cable_url, sizeof o->cable_url, "%s%s", UPD_TEST_BASE, c);
    upd_str(j, end, "date", o->date, sizeof o->date);
    upd_str(j, end, "branch", o->branch, sizeof o->branch);
    return NULL;
}

/* the Dreamcast test program (dccheck) of the newest test build: latest.json's "dccheck" is the
   path of its raw binary (sh-elf objcopy -O binary, loaded at 0x8c010000); dccheck fetches it
   through the box over the W5500 and starts it (dcprog.c) */
static inline const char *upd_parse_dccheck(const char *j, size_t n, char *ver, size_t vcap, char *url, size_t ucap) {
    const char *end = j + n;
    char path[160];
    if (!upd_str(j, end, "version", ver, vcap) || !ver[0]) return "no test build published";
    if (!upd_str(j, end, "dccheck", path, sizeof path) || !path[0]) return "this test build has no dccheck download";
    if (strstr(path, "..") || path[0] == '/') return "bad dccheck path";
    /* its own version is in the file name (dccheck-<ver>.bin): that is what dccheck compares with itself */
    const char *b = strrchr(path, '/'); b = b ? b + 1 : path;
    size_t bl = strlen(b);
    if (!strncmp(b, "dccheck-", 8) && bl > 12 && !strcmp(b + bl - 4, ".bin")) snprintf(ver, vcap, "%.*s", (int)(bl - 12), b + 8);
    snprintf(url, ucap, "%s%s", UPD_TEST_BASE, path);
    return NULL;
}

/* what to do: bit 1 the ESP32, bit 2 the cable (each when its version is not the offered one;
   a cable that does not answer counts as not needing it) */
static inline int upd_needed(const upd_offer_t *o, const char *esp_ver, const char *cable_ver) {
    if (!o->ver[0]) return 0;
    int w = 0;
    if (strcmp(esp_ver, o->ver)) w |= 1;
    if (cable_ver && cable_ver[0] && strcmp(cable_ver, o->ver)) w |= 2;
    return w;
}
