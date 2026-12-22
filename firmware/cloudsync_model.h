/* Cloud saves: what goes where, and which way a save moves (host-compilable).
 *
 * Layout on every service (WebDAV, Google Drive), under the folder the user chose:
 *   DC-PicoLink saves/<KEY>/<KEY>.VMS + <KEY>.VMI   the newest version, readable by other tools
 *   DC-PicoLink saves/<KEY>/v<NNNN>.DCI             every version uploaded (history)
 *   DC-PicoLink saves/<KEY>/state.txt               written last: what the newest version is
 * state.txt (plain text, one "name value" per line): version, time (unix), size, crc (CRC-32 of
 * the file's bytes), box (the box that wrote it).
 *
 * Which way (cs_decide), per key, from three CRCs: the box's newest save, the cloud's state.txt,
 * and the base (the CRC both sides had at the last sync; kept by the box):
 *   same on both            nothing (the base becomes it)
 *   cloud has none          upload
 *   only the box changed    upload        (cloud == base)
 *   only the cloud changed  download      (box == base: another box or a PC wrote it)
 *   both changed            conflict: the cloud's copy is kept on the box as a separate save
 *                           (<KEY>~C), the box's is uploaded; the page names both.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define CS_ROOT "DC-PicoLink saves"

enum { CS_NOTHING = 0, CS_UPLOAD, CS_DOWNLOAD, CS_CONFLICT };

typedef struct { bool have; uint32_t crc; } cs_side_t;

/* copy a string into a fixed field, always terminated (strncpy without its warnings) */
static inline void cs_cpy(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (!cap) return;
    for (; i + 1 < cap && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

static inline int cs_decide(cs_side_t box, cs_side_t cloud, cs_side_t base) {
    if (!box.have && !cloud.have) return CS_NOTHING;
    if (!cloud.have) return CS_UPLOAD;
    if (!box.have) return CS_DOWNLOAD;
    if (box.crc == cloud.crc) return CS_NOTHING;
    if (base.have && cloud.crc == base.crc) return CS_UPLOAD;
    if (base.have && box.crc == base.crc) return CS_DOWNLOAD;
    return CS_CONFLICT;
}

static inline uint32_t cs_crc32(const void *d, size_t n) {
    const uint8_t *p = d; uint32_t c = 0xFFFFFFFFu;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); }
    return ~c;
}

typedef struct { uint32_t version, time, size, crc; char box[24]; char title[64]; } cs_state_t;   /* title: Serial VMU images only */

static inline size_t cs_state_build(const cs_state_t *s, char *out, size_t cap) {
    int n = snprintf(out, cap, "dcplink-save 1\nversion %lu\ntime %lu\nsize %lu\ncrc %08lx\nbox %s\n",
                     (unsigned long)s->version, (unsigned long)s->time, (unsigned long)s->size, (unsigned long)s->crc, s->box);
    if (s->title[0] && n > 0 && (size_t)n < cap) n += snprintf(out + n, cap - (size_t)n, "title %s\n", s->title);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
static inline bool cs_state_parse(const char *t, size_t n, cs_state_t *s) {
    memset(s, 0, sizeof *s);
    if (n < 13 || strncmp(t, "dcplink-save ", 13)) return false;
    bool v = false, c = false;
    size_t i = 0;
    while (i < n) {
        size_t e = i; while (e < n && t[e] != '\n') e++;
        char line[80]; size_t l = e - i < sizeof line - 1 ? e - i : sizeof line - 1;
        memcpy(line, t + i, l); line[l] = 0;
        if (l && line[l - 1] == '\r') line[--l] = 0;
        char *sp = strchr(line, ' ');
        if (sp) {
            *sp = 0; const char *val = sp + 1;
            if (!strcmp(line, "version")) { s->version = (uint32_t)strtoul(val, NULL, 10); v = true; }
            else if (!strcmp(line, "time")) s->time = (uint32_t)strtoul(val, NULL, 10);
            else if (!strcmp(line, "size")) s->size = (uint32_t)strtoul(val, NULL, 10);
            else if (!strcmp(line, "crc")) { s->crc = (uint32_t)strtoul(val, NULL, 16); c = true; }
            else if (!strcmp(line, "box")) { cs_cpy(s->box, sizeof s->box, val); }
            else if (!strcmp(line, "title")) { cs_cpy(s->title, sizeof s->title, val); }
        }
        i = e + 1;
    }
    return v && c;
}

/* ---------- text helpers shared by the services ---------- */

/* base64 (Basic auth); returns the length written, 0 if it does not fit */
static inline size_t cs_b64(const uint8_t *in, size_t n, char *out, size_t cap) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        if (o + 4 >= cap) return 0;
        out[o++] = T[v >> 18 & 63]; out[o++] = T[v >> 12 & 63];
        out[o++] = i + 1 < n ? T[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? T[v & 63] : '=';
    }
    out[o] = 0;
    return o;
}

/* percent-encode for a URL path segment (or a query value with plus=false) */
static inline size_t cs_urlenc(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (; *in; in++) {
        unsigned char c = (unsigned char)*in;
        bool keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (keep) { if (o + 1 >= cap) return 0; out[o++] = (char)c; }
        else { if (o + 3 >= cap) return 0; o += (size_t)snprintf(out + o, cap - o, "%%%02X", c); }
    }
    out[o] = 0;
    return o;
}
static inline size_t cs_urldec(const char *in, size_t n, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < cap; i++) {
        if (in[i] == '%' && i + 2 < n) {
            char h[3] = { in[i + 1], in[i + 2], 0 };
            out[o++] = (char)strtoul(h, NULL, 16); i += 2;
        } else out[o++] = in[i];
    }
    out[o] = 0;
    return o;
}

/* ---------- WebDAV ----------
   PROPFIND (Depth: 1) answers a multistatus: one <response> per entry with <href> and
   <propstat><prop>... The servers differ in their namespace prefixes (D:, d:, lp1:, none):
   elements are matched by their local name. */
#define DAV_PROPFIND_BODY "<?xml version=\"1.0\" encoding=\"utf-8\"?><d:propfind xmlns:d=\"DAV:\"><d:prop>" \
                          "<d:resourcetype/><d:getcontentlength/><d:getlastmodified/><d:getetag/></d:prop></d:propfind>"

typedef struct { char name[64]; bool dir; uint32_t size; char etag[48], mod[40]; } dav_entry_t;

/* what tells a folder changed: its ETag and last-modified time (0: the server gives neither) */
static inline uint32_t dav_sig(const dav_entry_t *e) {
    if (!e->etag[0] && !e->mod[0]) return 0;
    char t[96]; int n = snprintf(t, sizeof t, "%s|%s", e->etag, e->mod);
    uint32_t c = cs_crc32(t, n > 0 ? (size_t)n : 0);
    return c ? c : 1;
}

/* the next element with local name `tag` from p (opening tag); returns a pointer after its '>' or NULL */
static inline const char *dav__open(const char *p, const char *end, const char *tag, bool *selfclose) {
    size_t tl = strlen(tag);
    while (p < end) {
        const char *lt = memchr(p, '<', (size_t)(end - p));
        if (!lt) return NULL;
        const char *q = lt + 1;
        if (q < end && (*q == '/' || *q == '?' || *q == '!')) { p = q; continue; }
        const char *ne = q; while (ne < end && *ne != '>' && *ne != ' ' && *ne != '/' && *ne != '\t' && *ne != '\n' && *ne != '\r') ne++;
        const char *colon = q; for (const char *k = q; k < ne; k++) if (*k == ':') colon = k + 1;
        if ((size_t)(ne - colon) == tl && !strncmp(colon, tag, tl)) {
            const char *gt = memchr(ne, '>', (size_t)(end - ne));
            if (!gt) return NULL;
            if (selfclose) *selfclose = gt[-1] == '/';
            return gt + 1;
        }
        p = ne;
    }
    return NULL;
}
/* the matching close tag of local name `tag` */
static inline const char *dav__close(const char *p, const char *end, const char *tag) {
    size_t tl = strlen(tag);
    while (p < end) {
        const char *lt = memchr(p, '<', (size_t)(end - p));
        if (!lt || lt + 1 >= end) return NULL;
        if (lt[1] == '/') {
            const char *q = lt + 2, *ne = q; while (ne < end && *ne != '>') ne++;
            const char *colon = q; for (const char *k = q; k < ne; k++) if (*k == ':') colon = k + 1;
            if ((size_t)(ne - colon) == tl && !strncmp(colon, tag, tl)) return lt;
        }
        p = lt + 1;
    }
    return NULL;
}
static inline size_t dav__text(const char *p, const char *end, const char *tag, char *out, size_t cap) {
    bool sc = false;
    const char *a = dav__open(p, end, tag, &sc);
    out[0] = 0;
    if (!a || sc) return 0;
    const char *b = dav__close(a, end, tag);
    if (!b) return 0;
    while (a < b && (*a == ' ' || *a == '\n' || *a == '\r' || *a == '\t')) a++;
    while (b > a && (b[-1] == ' ' || b[-1] == '\n' || b[-1] == '\r' || b[-1] == '\t')) b--;
    size_t n = (size_t)(b - a) < cap - 1 ? (size_t)(b - a) : cap - 1;
    memcpy(out, a, n); out[n] = 0;
    return n;
}

/* the entries of a PROPFIND answer; the folder itself (the first, or the one equal to `self`)
   is skipped. Names are the last part of each href, decoded. Returns the count. */
static inline int dav_parse_propfind(const char *x, size_t n, const char *self_path, dav_entry_t *out, int max) {
    const char *p = x, *end = x + n;
    int k = 0;
    while (k < max) {
        const char *r = dav__open(p, end, "response", NULL);
        if (!r) break;
        const char *re = dav__close(r, end, "response");
        if (!re) break;
        char href[256]; dav__text(r, re, "href", href, sizeof href);
        size_t hl = strlen(href);
        char dec[256]; cs_urldec(href, hl, dec, sizeof dec);
        size_t dl = strlen(dec);
        bool dir = false;
        { bool sc; const char *rt = dav__open(r, re, "resourcetype", &sc);
          if (rt && !sc) { const char *rte = dav__close(rt, re, "resourcetype"); if (rte && dav__open(rt, rte, "collection", NULL)) dir = true; } }
        if (dl && dec[dl - 1] == '/') { dir = true; dec[--dl] = 0; }
        const char *slash = strrchr(dec, '/');
        const char *name = slash ? slash + 1 : dec;
        bool self = false;
        if (self_path && *self_path) {
            char sp[256]; cs_cpy(sp, sizeof sp, self_path);
            size_t sl = strlen(sp); while (sl && sp[sl - 1] == '/') sp[--sl] = 0;
            if (dl >= sl && !strcmp(dec + dl - sl, sp)) self = true;
        }
        if (!self && *name) {
            dav_entry_t *e = &out[k++];
            memset(e, 0, sizeof *e);
            cs_cpy(e->name, sizeof e->name, name);
            e->dir = dir;
            char t[32]; dav__text(r, re, "getcontentlength", t, sizeof t); e->size = (uint32_t)strtoul(t, NULL, 10);
            dav__text(r, re, "getetag", e->etag, sizeof e->etag);
            dav__text(r, re, "getlastmodified", e->mod, sizeof e->mod);
        }
        p = re + 1;
    }
    return k;
}

/* base URL + path parts -> a URL (each part percent-encoded); base may end with '/' or not */
static inline size_t dav_url(const char *base, const char *const *parts, int np, bool dir, char *out, size_t cap) {
    size_t o = 0, bl = strlen(base);
    while (bl && base[bl - 1] == '/') bl--;
    if (bl + 1 >= cap) return 0;
    memcpy(out, base, bl); o = bl;
    for (int i = 0; i < np; i++) {
        if (o + 2 >= cap) return 0;
        out[o++] = '/';
        size_t w = cs_urlenc(parts[i], out + o, cap - o);
        if (!w && parts[i][0]) return 0;
        o += w;
    }
    if (dir) { if (o + 2 >= cap) return 0; out[o++] = '/'; }
    out[o] = 0;
    return o;
}

/* ---------- Google Drive ----------
   Sign-in as on a TV (OAuth 2.0 device flow): the box asks for a code, the page shows it with
   google.com/device, the box polls until the user said yes, and keeps the refresh token.
   Scope drive.file: the box sees only what it made. The OAuth client (ID and secret, type
   "TVs and Limited Input devices") is the user's own, typed in on the page: never in the repo. */
#define GD_SCOPE        "https://www.googleapis.com/auth/drive.file"
#define GD_DEVICE_URL   "https://oauth2.googleapis.com/device/code"
#define GD_TOKEN_URL    "https://oauth2.googleapis.com/token"
#define GD_FILES_URL    "https://www.googleapis.com/drive/v3/files"
#define GD_UPLOAD_URL   "https://www.googleapis.com/upload/drive/v3/files"
#define GD_FOLDER_MIME  "application/vnd.google-apps.folder"
#define GD_DEVICE_GRANT "urn:ietf:params:oauth:grant-type:device_code"

/* a JSON string value of "key" (the first after p); handles \" \\ \/ \n \uXXXX (as '?') */
static inline bool cs_json_str(const char *p, const char *end, const char *key, char *out, size_t cap) {
    size_t kl = strlen(key);
    out[0] = 0;
    for (const char *q = p; q + kl + 2 < end; q++) {
        if (*q != '"' || strncmp(q + 1, key, kl) || q[kl + 1] != '"') continue;
        const char *v = q + kl + 2;
        while (v < end && (*v == ' ' || *v == ':' || *v == '\t' || *v == '\n' || *v == '\r')) v++;
        if (v >= end || *v != '"') return false;
        v++;
        size_t o = 0;
        while (v < end && *v != '"') {
            char c = *v++;
            if (c == '\\' && v < end) {
                char e = *v++;
                c = e == 'n' ? '\n' : e == 't' ? '\t' : e;
                if (e == 'u') { v += 4; c = '?'; }
            }
            if (o + 1 < cap) out[o++] = c;
        }
        out[o] = 0;
        return true;
    }
    return false;
}
static inline bool cs_json_num(const char *p, const char *end, const char *key, long *out) {
    size_t kl = strlen(key);
    for (const char *q = p; q + kl + 2 < end; q++) {
        if (*q != '"' || strncmp(q + 1, key, kl) || q[kl + 1] != '"') continue;
        const char *v = q + kl + 2;
        while (v < end && (*v == ' ' || *v == ':' || *v == '\t' || *v == '\n' || *v == '\r')) v++;
        if (v >= end || !((*v >= '0' && *v <= '9') || *v == '-')) return false;
        *out = strtol(v, NULL, 10);
        return true;
    }
    return false;
}

typedef struct { char device_code[160], user_code[24], url[64]; long expires, interval; } gd_device_t;
static inline bool gd_parse_device(const char *j, size_t n, gd_device_t *d) {
    memset(d, 0, sizeof *d);
    const char *e = j + n;
    if (!cs_json_str(j, e, "device_code", d->device_code, sizeof d->device_code) ||
        !cs_json_str(j, e, "user_code", d->user_code, sizeof d->user_code)) return false;
    if (!cs_json_str(j, e, "verification_url", d->url, sizeof d->url)) cs_json_str(j, e, "verification_uri", d->url, sizeof d->url);
    if (!cs_json_num(j, e, "expires_in", &d->expires)) d->expires = 1800;
    if (!cs_json_num(j, e, "interval", &d->interval)) d->interval = 5;
    return true;
}

enum { GD_TOK_OK = 0, GD_TOK_PENDING, GD_TOK_SLOW, GD_TOK_DENIED, GD_TOK_EXPIRED, GD_TOK_ERROR };
typedef struct { char access[2048], refresh[512]; long expires; char error[48]; } gd_token_t;
static inline int gd_parse_token(const char *j, size_t n, gd_token_t *t) {
    const char *e = j + n;
    t->error[0] = 0;
    if (cs_json_str(j, e, "error", t->error, sizeof t->error)) {
        if (!strcmp(t->error, "authorization_pending")) return GD_TOK_PENDING;
        if (!strcmp(t->error, "slow_down")) return GD_TOK_SLOW;
        if (!strcmp(t->error, "access_denied")) return GD_TOK_DENIED;
        if (!strcmp(t->error, "expired_token")) return GD_TOK_EXPIRED;
        return GD_TOK_ERROR;
    }
    if (!cs_json_str(j, e, "access_token", t->access, sizeof t->access)) return GD_TOK_ERROR;
    char r[sizeof t->refresh];
    if (cs_json_str(j, e, "refresh_token", r, sizeof r)) strcpy(t->refresh, r);   /* a refresh answer has none: keep the old */
    if (!cs_json_num(j, e, "expires_in", &t->expires)) t->expires = 3600;
    return GD_TOK_OK;
}

/* the form bodies (application/x-www-form-urlencoded) */
static inline size_t gd_body_device(const char *client_id, char *out, size_t cap) {
    char id[160]; if (!cs_urlenc(client_id, id, sizeof id)) return 0;
    char sc[96]; cs_urlenc(GD_SCOPE, sc, sizeof sc);
    int n = snprintf(out, cap, "client_id=%s&scope=%s", id, sc);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
static inline size_t gd_body_poll(const char *client_id, const char *secret, const char *device_code, char *out, size_t cap) {
    char id[160], se[96], dc[256], gt[80];
    if (!cs_urlenc(client_id, id, sizeof id) || !cs_urlenc(secret, se, sizeof se) || !cs_urlenc(device_code, dc, sizeof dc)) return 0;
    cs_urlenc(GD_DEVICE_GRANT, gt, sizeof gt);
    int n = snprintf(out, cap, "client_id=%s&client_secret=%s&device_code=%s&grant_type=%s", id, se, dc, gt);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
static inline size_t gd_body_refresh(const char *client_id, const char *secret, const char *refresh, char *out, size_t cap) {
    char id[160], se[96], rt[768];
    if (!cs_urlenc(client_id, id, sizeof id) || !cs_urlenc(secret, se, sizeof se) || !cs_urlenc(refresh, rt, sizeof rt)) return 0;
    int n = snprintf(out, cap, "client_id=%s&client_secret=%s&refresh_token=%s&grant_type=refresh_token", id, se, rt);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

/* files.list for one name in one folder ("root" for the top) */
static inline size_t gd_url_find(const char *parent, const char *name, bool folder, char *out, size_t cap) {
    char esc[160]; size_t o = 0;
    for (const char *c = name; *c && o + 2 < sizeof esc; c++) { if (*c == '\'' || *c == '\\') esc[o++] = '\\'; esc[o++] = *c; }
    esc[o] = 0;
    char q[400];
    snprintf(q, sizeof q, "name='%s' and '%s' in parents and trashed=false%s", esc, parent,
             folder ? " and mimeType='" GD_FOLDER_MIME "'" : "");
    char qe[800]; if (!cs_urlenc(q, qe, sizeof qe)) return 0;
    int n = snprintf(out, cap, GD_FILES_URL "?q=%s&fields=files(id,name,size)&spaces=drive", qe);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
/* the first file's id in a files.list answer; false = none */
static inline bool gd_first_id(const char *j, size_t n, char *id, size_t cap) {
    const char *e = j + n;
    const char *f = strstr(j, "\"files\"");
    if (!f || f >= e) return false;
    return cs_json_str(f, e, "id", id, cap);
}
/* the metadata of a new folder */
static inline size_t gd_json_folder(const char *parent, const char *name, char *out, size_t cap) {
    int n = snprintf(out, cap, "{\"name\":\"%s\",\"mimeType\":\"" GD_FOLDER_MIME "\",\"parents\":[\"%s\"]}", name, parent);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
/* a multipart upload (a new file): metadata + bytes; returns the header part's length, the
   caller sends head, data, tail (gd_mp_tail) with Content-Type multipart/related; boundary=GD_MP_B */
#define GD_MP_B "dcplink-part-7d1f"
static inline size_t gd_mp_head(const char *parent, const char *name, const char *mime, char *out, size_t cap) {
    int n = snprintf(out, cap, "--" GD_MP_B "\r\nContent-Type: application/json; charset=UTF-8\r\n\r\n"
                     "{\"name\":\"%s\",\"parents\":[\"%s\"]}\r\n--" GD_MP_B "\r\nContent-Type: %s\r\n\r\n", name, parent, mime);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
static inline const char *gd_mp_tail(void) { return "\r\n--" GD_MP_B "--\r\n"; }

/* Drive's changes list (changes?pageToken=...&fields=nextPageToken,newStartPageToken,changes(removed,file(name,parents))):
   each change's file name and first parent folder id; the tokens for the next poll. Returns the
   number of changes read into out (up to max), -1 if it is not such an answer. */
typedef struct { char name[64], parent[64]; } gd_change_t;
static inline int gd_parse_changes(const char *j, size_t n, gd_change_t *out, int max, char *next, size_t ncap, char *newstart, size_t scap) {
    const char *e = j + n;
    next[0] = newstart[0] = 0;
    cs_json_str(j, e, "nextPageToken", next, ncap);
    cs_json_str(j, e, "newStartPageToken", newstart, scap);
    const char *c = strstr(j, "\"changes\"");
    if (!c || c >= e) return next[0] || newstart[0] ? 0 : -1;
    int k = 0;
    const char *p = c;
    while (k < max) {
        const char *f = strstr(p, "\"file\"");
        if (!f || f >= e) break;
        const char *ob = memchr(f, '{', (size_t)(e - f));
        if (!ob) break;
        int depth = 0; const char *q = ob;
        for (; q < e; q++) { if (*q == '{') depth++; else if (*q == '}' && --depth == 0) break; }
        if (q >= e) break;
        gd_change_t *g = &out[k];
        memset(g, 0, sizeof *g);
        cs_json_str(ob, q, "name", g->name, sizeof g->name);
        const char *pa = strstr(ob, "\"parents\"");
        if (pa && pa < q) {
            const char *b = memchr(pa, '[', (size_t)(q - pa));
            const char *qs = b ? memchr(b, '"', (size_t)(q - b)) : NULL;
            const char *qe = qs ? memchr(qs + 1, '"', (size_t)(q - qs - 1)) : NULL;
            if (qe && (size_t)(qe - qs - 1) < sizeof g->parent) { memcpy(g->parent, qs + 1, (size_t)(qe - qs - 1)); g->parent[qe - qs - 1] = 0; }
        }
        k++;
        p = q;
    }
    return k;
}
