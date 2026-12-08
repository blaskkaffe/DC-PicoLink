#include "atmodem.h"
#include <stdio.h>
#include <string.h>
#include <ctype.h>

#define DLE 0x10
#define ETX 0x03

enum { R_OK = 0, R_CONNECT = 1, R_RING = 2, R_NO_CARRIER = 3, R_ERROR = 4, R_NO_DIALTONE = 6 };
static const char *const rtext[] = { "OK", "CONNECT", "RING", "NO CARRIER", "ERROR", "", "NO DIALTONE" };

static void out(atm_t *a, const char *s, size_t n) { if (n) a->io.write(a->io.user, (const uint8_t *)s, n); }
static void outs(atm_t *a, const char *s) { out(a, s, strlen(s)); }

static void result(atm_t *a, int code, int rate)
{
    if (a->quiet) return;
    char b[40];
    int n;
    if (a->verbose) {
        if (code == R_CONNECT && rate > 0) n = snprintf(b, sizeof b, "\r\nCONNECT %d\r\n", rate);
        else n = snprintf(b, sizeof b, "\r\n%s\r\n", rtext[code]);
    } else {
        n = snprintf(b, sizeof b, "%d\r", code);
    }
    out(a, b, (size_t)n);
}

static void info(atm_t *a, const char *text)
{
    outs(a, a->verbose ? "\r\n" : "");
    outs(a, text);
    outs(a, "\r\n");
}

static void dcd(atm_t *a, bool on) { if (a->io.set_dcd) a->io.set_dcd(a->io.user, on); }

static void defaults(atm_t *a)
{
    a->echo = true;
    a->verbose = true;
    a->quiet = false;
    a->fclass = 0;
    a->vsm = 1;
    memset(a->s, 0, sizeof a->s);
    a->s[2] = '+'; a->s[3] = '\r'; a->s[4] = '\n'; a->s[5] = 8;
    a->s[6] = 2; a->s[7] = 50; a->s[8] = 2; a->s[10] = 14; a->s[12] = 50; a->s[25] = 200;
}

void atm_init(atm_t *a, line_t *line, const atm_io_t *io, const char *ident)
{
    memset(a, 0, sizeof *a);
    a->io = *io;
    a->line = line;
    a->dtr = true;
    snprintf(a->ident, sizeof a->ident, "%s", ident ? ident : "DC-PicoLink soft modem");
    defaults(a);
}

/* end any call or voice mode and go back to command mode */
static void go_idle(atm_t *a)
{
    if (a->call || a->mode == ATM_ANSWERING || a->mode == ATM_DATA) line_hangup(a->line);
    line_voice(a->line, false);
    if (a->call) dcd(a, false);
    a->call = false;
    a->mode = ATM_CMD;
    a->plus = 0;
}

static int num(const char **p)
{
    int v = 0;
    while (isdigit((unsigned char)**p)) { v = v * 10 + (**p - '0'); (*p)++; if (v > 100000) v = 100000; }
    return v;
}

/* extended command: name is upper-cased, p points after it ('=', '?' or end). Returns -1 for
 * ERROR, 0 for OK, 1 when it already answered (CONNECT for +VTX). */
static int extended(atm_t *a, const char *name, const char *arg)
{
    bool query = arg[0] == '?';
    bool test = arg[0] == '=' && arg[1] == '?';
    bool set = arg[0] == '=' && !test;
    const char *v = arg + 1;
    char t[96];

    if (!strcmp(name, "+FCLASS")) {
        if (test) { info(a, "0,8"); return 0; }
        if (query) { snprintf(t, sizeof t, "%d", a->fclass); info(a, t); return 0; }
        if (set && (!strcmp(v, "0") || !strcmp(v, "8") || !strcmp(v, "8.0") || !strcmp(v, "0.0"))) { a->fclass = v[0] - '0'; return 0; }
        return -1;
    }
    if (!strcmp(name, "+VSM")) {
        if (test) {
            info(a, "1,\"8-BIT UNSIGNED PCM\",(8000),(0),(0)");
            outs(a, "128,\"8-BIT LINEAR\",(8000),(0),(0)\r\n");
            return 0;
        }
        if (query) { snprintf(t, sizeof t, "%d,8000,0,0", a->vsm); info(a, t); return 0; }
        if (set) {
            const char *q = v;
            int mode = num(&q);
            if ((mode == 1 || mode == 128) && (*q == 0 || (q[0] == ',' && !strncmp(q + 1, "8000", 4)))) { a->vsm = mode; return 0; }
        }
        return -1;
    }
    if (!strcmp(name, "+VTX")) {
        if (a->fclass != 8) return -1;
        a->mode = ATM_VTX;
        a->vtx_dle = false;
        line_voice(a->line, true);
        result(a, R_CONNECT, 0);
        return 1;
    }
    if (!strcmp(name, "+VRX")) return -1;                 /* not needed by DreamPi or PicoLink */
    if (!strcmp(name, "+MS")) {
        if (test) { info(a, "+MS: (V22,V22B,V32,V32B,V34),(0,1),(300-33600),(300-33600)"); return 0; }
        if (query) { info(a, a->ms[0] ? a->ms : "+MS: V32B,1,1200,14400"); return 0; }
        if (!set) return -1;
        /* <carrier>[,<automode>[,<min_rate>[,<max_rate>]]] */
        char car[8] = { 0 };
        int k = 0;
        const char *q = v;
        while (*q && *q != ',' && k < 7) car[k++] = *q++;
        int autom = 1, lo = 0, hi = 0;
        if (*q == ',') { q++; if (isdigit((unsigned char)*q)) autom = num(&q); }
        if (*q == ',') { q++; lo = num(&q); }
        if (*q == ',') { q++; hi = num(&q); }
        line_config_t c = a->line->cfg;
        int top;
        if (!strcmp(car, "V22") || !strcmp(car, "V22B")) {
            top = car[3] == 'B' ? 2400 : 1200;
            c.v34_enable = false; c.v32_enable = false; c.v22_enable = true;
            c.max_rate = (hi && hi < top) ? (hi >= 2400 ? 2400 : 1200) : top;
        } else if (!strcmp(car, "V32") || !strcmp(car, "V32B")) {
            top = car[3] == 'B' ? 14400 : 9600;
            if (!hi || hi > top) hi = top;
            if (lo < 4800) lo = 4800;
            static const int r[] = { 4800, 7200, 9600, 12000, 14400 };
            static const int m[] = { V32_RATE_4800, V32_RATE_7200, V32_RATE_9600, V32_RATE_12000, V32_RATE_14400 };
            c.v32_rates = 0;
            for (int i = 0; i < 5; i++) if (r[i] >= lo && r[i] <= hi) c.v32_rates |= m[i];
            if (!c.v32_rates) return -1;
            c.v34_enable = false; c.v32_enable = true; c.v22_enable = autom != 0; c.max_rate = 2400;
        } else if (!strcmp(car, "V34")) {
            c.v34_enable = true; c.v8_enable = true;
            c.v34_min_rate = lo >= 2400 ? lo : 2400;
            c.v34_max_rate = hi && hi <= 33600 ? hi : 33600;
            c.v32_enable = autom != 0; c.v22_enable = autom != 0;
            c.v32_rates = V32_RATE_ALL; c.max_rate = 2400;
        } else return -1;
        if (strcmp(car, "V34")) c.v8_enable = false;
        if (!line_request_config(a->line, &c)) return -1;
        snprintf(a->ms, sizeof a->ms, "+MS: %s,%d,%d,%d", car, autom, lo, hi);
        return 0;
    }
    if (!strcmp(name, "+GMI")) { info(a, "DC-PicoLink"); return 0; }
    if (!strcmp(name, "+GMM")) { info(a, a->ident); return 0; }
    if (!strcmp(name, "+GMR")) { info(a, "dcmodem " __DATE__); return 0; }
    if (!strcmp(name, "+GCAP")) { info(a, "+FCLASS,+MS,+V"); return 0; }
    if (!strncmp(name, "+V", 2) || !strcmp(name, "+MS") || !strcmp(name, "+DS") || !strcmp(name, "+ES") ||
        !strcmp(name, "+IFC") || !strcmp(name, "+IPR") || !strcmp(name, "+ICF") || !strcmp(name, "+DR") || !strcmp(name, "+ER"))
        return 0;                                         /* accepted, no effect */
    return -1;
}

static void execute(atm_t *a, const char *line)
{
    const char *p = line;
    while (*p && !((p[0] == 'A' || p[0] == 'a') && (p[1] == 'T' || p[1] == 't'))) p++;
    if (!*p) return;                                      /* no AT: ignored, like Hayes modems */
    p += 2;
    for (;;) {
        while (*p == ' ') p++;
        if (!*p) break;
        char c = (char)toupper((unsigned char)*p++);
        int v;
        switch (c) {
        case 'E': a->echo = num(&p) != 0; break;
        case 'Q': a->quiet = num(&p) != 0; break;
        case 'V': a->verbose = num(&p) != 0; break;
        case 'X': case 'M': case 'L': case 'W': case 'B': case 'N': case 'Y': case 'P': case 'T': case 'C': num(&p); break;
        case 'Z':
            go_idle(a);
            defaults(a);
            result(a, R_OK, 0);
            return;
        case 'H':
            v = num(&p);
            if (v == 0) go_idle(a);
            break;
        case 'A':
            line_voice(a->line, false);
            a->mode = ATM_ANSWERING;
            a->answer_at = a->now;
            line_answer(a->line);
            return;                                       /* CONNECT or NO CARRIER comes later */
        case 'D':
            /* calling out (XBAND's ATX1D) is not done yet */
            result(a, R_NO_CARRIER, 0);
            return;
        case 'O':
            num(&p);
            if (a->call) { a->mode = ATM_DATA; a->plus = 0; result(a, R_CONNECT, a->rate); }
            else result(a, R_NO_CARRIER, 0);
            return;
        case 'I': {
            v = num(&p);
            const char *t = v && a->io.info ? a->io.info(a->io.user, v) : NULL;
            if (t) {                                      /* may be several lines */
                outs(a, a->verbose ? "\r\n" : "");
                outs(a, t);
            } else info(a, a->ident);
            break;
        }
        case 'S': {
            int r = num(&p);
            if (*p == '=') { p++; v = num(&p); if (r < (int)sizeof a->s) a->s[r] = (uint8_t)v; }
            else if (*p == '?') {
                p++;
                char t[8];
                snprintf(t, sizeof t, "%03d", r < (int)sizeof a->s ? a->s[r] : 0);
                info(a, t);
            }
            break;
        }
        case '&':
            c = (char)toupper((unsigned char)*p);
            if (!c) { result(a, R_ERROR, 0); return; }
            p++;
            v = num(&p);
            if (c == 'F') { go_idle(a); defaults(a); }
            break;
        case '\\': case '%':
            if (!*p) { result(a, R_ERROR, 0); return; }
            p++;
            num(&p);
            break;
        case '+': case '#': {
            char name[16];
            int k = 0;
            name[k++] = '+';
            while (*p && *p != '=' && *p != '?' && *p != ';' && k < (int)sizeof name - 1) name[k++] = (char)toupper((unsigned char)*p++);
            name[k] = 0;
            char arg[64];
            int j = 0;
            while (*p && *p != ';' && j < (int)sizeof arg - 1) arg[j++] = (char)toupper((unsigned char)*p++);
            arg[j] = 0;
            if (*p == ';') p++;
            int r = extended(a, name, arg);
            if (r < 0) { result(a, R_ERROR, 0); return; }
            if (r > 0) return;
            break;
        }
        default:
            result(a, R_ERROR, 0);
            return;
        }
    }
    result(a, R_OK, 0);
}

static void cmd_byte(atm_t *a, uint8_t b)
{
    if (a->echo) out(a, (const char *)&b, 1);
    if (b == a->s[3]) {
        a->buf[a->n] = 0;
        a->n = 0;
        execute(a, a->buf);
        return;
    }
    if (b == a->s[4] || b == 0) return;
    if (b == a->s[5]) { if (a->n) a->n--; return; }
    if (a->n < (int)sizeof a->buf - 1) a->buf[a->n++] = (char)b;
}

size_t atm_host_input(atm_t *a, const uint8_t *p, size_t n, uint32_t now_ms)
{
    a->now = now_ms;
    size_t i = 0;
    while (i < n) {
        uint8_t b = p[i];
        switch (a->mode) {
        case ATM_CMD:
        case ATM_ONLINE_CMD:
            cmd_byte(a, b);
            i++;
            break;
        case ATM_VTX:
            if (a->vtx_dle) {
                a->vtx_dle = false;
                if (b == ETX) {                           /* end of the voice data */
                    line_voice(a->line, false);
                    a->mode = ATM_CMD;
                    result(a, R_OK, 0);
                } else if (b == DLE) {
                    if (!line_voice_space(a->line)) { a->vtx_dle = true; return i; }
                    line_voice_write(a->line, &b, 1);
                }                                         /* other DLE pairs: ignored */
                i++;
            } else if (b == DLE) {
                a->vtx_dle = true;
                i++;
            } else {
                if (!line_voice_space(a->line)) return i;
                line_voice_write(a->line, &b, 1);
                i++;
            }
            break;
        case ATM_ANSWERING:
            i++;                                          /* ignored while the modems train */
            break;
        case ATM_DATA: {
            uint32_t guard = a->s[12] * 20u;
            if (b == a->s[2] && a->s[2] < 128) {
                if (a->plus == 0 ? now_ms - a->last_host >= guard : (a->plus < 3 && now_ms - a->plus_at < guard)) {
                    a->plus++;
                    a->plus_at = now_ms;
                } else a->plus = 0;
            } else a->plus = 0;
            if (!line_write_space(a->line)) return i;
            line_write(a->line, &b, 1);
            a->last_host = now_ms;
            i++;
            break;
        }
        }
    }
    return i;
}

static void dtr_check(atm_t *a);

void atm_poll(atm_t *a, uint32_t now_ms)
{
    a->now = now_ms;
    dtr_check(a);
    if (a->mode == ATM_DATA) {
        uint8_t b[64];
        for (;;) {
            size_t want = sizeof b;
            if (a->io.room) { size_t r = a->io.room(a->io.user); if (r < want) want = r; }
            size_t k = want ? line_read(a->line, b, want) : 0;
            if (!k) break;
            out(a, (const char *)b, k);
        }
        if (a->plus == 3 && now_ms - a->plus_at >= a->s[12] * 20u) {
            a->plus = 0;
            a->mode = ATM_ONLINE_CMD;
            result(a, R_OK, 0);
        }
    } else if (a->mode == ATM_ONLINE_CMD) {
        uint8_t b[64];
        while (line_read(a->line, b, sizeof b) > 0) { }  /* not kept while in command mode */
    } else if (a->mode == ATM_ANSWERING) {
        if (now_ms - a->answer_at > a->s[7] * 1000u + 5000u) {   /* S7 + time for the answer tone */
            line_hangup(a->line);
            a->mode = ATM_CMD;
            result(a, R_NO_CARRIER, 0);
        }
    }
}

void atm_line_event(atm_t *a, line_event_t ev, int arg, const char *str)
{
    (void)str;
    switch (ev) {
    case LEV_DIGIT:
        if (a->mode == ATM_VTX || (a->fclass == 8 && a->mode == ATM_CMD)) {
            uint8_t d[2] = { DLE, (uint8_t)arg };
            out(a, (const char *)d, 2);
        }
        break;
    case LEV_CONNECT:
        if (a->mode == ATM_ANSWERING) {
            a->mode = ATM_DATA;
            a->call = true;
            a->rate = arg;
            a->plus = 0;
            a->last_host = a->now;
            dcd(a, true);
            result(a, R_CONNECT, arg);
        }
        break;
    case LEV_NO_CARRIER:
        if (a->mode == ATM_ANSWERING || a->call) {
            uint8_t b[64];
            if (a->mode == ATM_DATA)                      /* the last bytes first */
                for (size_t k; (k = line_read(a->line, b, sizeof b)) > 0;) out(a, (const char *)b, k);
            if (a->call) dcd(a, false);
            a->call = false;
            a->mode = ATM_CMD;
            result(a, R_NO_CARRIER, 0);
        }
        break;
    default:
        break;
    }
}

void atm_set_dtr(atm_t *a, bool dtr)
{
    if (a->dtr && !dtr) a->dtr_low_at = a->now;
    a->dtr = dtr;
}

/* &D2: DTR off for S25 (1/100 s) hangs up and returns to command mode */
static void dtr_check(atm_t *a)
{
    if (a->dtr || (a->mode == ATM_CMD && !a->call)) return;
    if (a->now - a->dtr_low_at >= a->s[25] * 10u) go_idle(a);
}
