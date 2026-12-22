/*
 * openMenu's Serial VMU images in the cloud (svmucloud_model.h): two consoles with a box each and one cloud. Every
 * image carries which session made it and which session it went on from, so a lost session is seen. Requests fail
 * at random and uploads break off anywhere (a power cut).
 */
#include <stdio.h>
#include <stdlib.h>
#include "../svmucloud_model.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define IMG 2048
typedef struct { char key[SC_KEY], name[16]; uint8_t d[IMG]; size_t n; } cf_t;
static cf_t cl[400]; static int ncl, fail_pm;
typedef struct { char key[SC_KEY]; uint8_t d[IMG]; uint32_t ver; bool have; cs_side_t base; } bf_t;
typedef struct { bf_t f[40]; int n; char last[24], title[64]; bool used; } box_t;
static box_t bx[2];
static bool broken(void) { return fail_pm && rand() % 1000 < fail_pm; }
static cf_t *cfind(const char *k, const char *n, bool make) {
    for (int i = 0; i < ncl; i++) if (!strcmp(cl[i].key, k) && !strcmp(cl[i].name, n)) return &cl[i];
    if (!make) return NULL;
    cs_cpy(cl[ncl].key, SC_KEY, k); cs_cpy(cl[ncl].name, 16, n); return &cl[ncl++];
}
static bf_t *bfind(box_t *b, const char *k) {
    for (int i = 0; i < b->n; i++) if (!strcmp(b->f[i].key, k)) return &b->f[i];
    cs_cpy(b->f[b->n].key, SC_KEY, k); return &b->f[b->n++];
}
static int o_get(void *c, const char *k, const char *n, uint8_t *out, size_t cap, size_t *got) {
    (void)c; if (broken()) return rand() % 2 ? -1 : 503;
    cf_t *f = cfind(k, n, false); if (!f) return 404;
    *got = f->n < cap ? f->n : cap; memcpy(out, f->d, *got); return 200;
}
static int o_put(void *c, const char *k, const char *n, const void *d, size_t l) {
    (void)c; cf_t *f;
    if (broken()) { if (rand() % 2) { f = cfind(k, n, true); f->n = l / 2; memcpy(f->d, d, l / 2); } return -1; }   /* half of it arrived */
    f = cfind(k, n, true); f->n = l; memcpy(f->d, d, l); return 201;
}
static int o_read(void *c, const char *k, uint8_t *b, size_t cap, uint32_t *s, uint32_t *v, uint32_t *t) {
    (void)cap; bf_t *f = bfind(c, k); if (!f->have) return 0; memcpy(b, f->d, IMG); *s = IMG; *v = f->ver; *t = 5; return 1; }
static bool o_write(void *c, const char *k, const uint8_t *d, uint32_t n, uint32_t t) {
    (void)t; if (((box_t *)c)->used) return false; bf_t *f = bfind(c, k); memcpy(f->d, d, n); f->ver++; f->have = true; return true; }
static bool o_has(void *c, const char *k) { return bfind(c, k)->have; }
static bool o_play(void *c, const char *k) { box_t *b = c; return sc_in_play(k, b->last, strlen(b->last)); }
static void o_tget(void *c, const char *k, char *o, size_t cap) { (void)k; cs_cpy(o, cap, ((box_t *)c)->title); }
static void o_tset(void *c, const char *k, const char *t) { (void)k; cs_cpy(((box_t *)c)->title, 64, t); }
static cs_side_t o_bg(void *c, const char *k) { return bfind(c, k)->base; }
static void o_bs(void *c, const char *k, uint32_t crc) { bfind(c, k)->base = (cs_side_t){ true, crc }; }
static uint8_t buf[IMG];
static int sync1(int b, const char *k, int *did) {
    sc_io_t o = { &bx[b], o_get, o_put, o_read, o_write, o_has, o_play, o_tget, o_tset, o_bg, o_bs, b ? "box-b" : "box-a" };
    return sc_sync(&o, k, buf, IMG, did);
}
static void sync_box(int b) { int d; for (int s = 1; s <= 5; s++) { char k[SC_KEY]; sc_with_slot("@HDR-0001.SLOT1.VMU", s, k); sync1(b, k, &d); } }
/* a session: the slot's image goes to the VMU, the game adds its mark, openMenu copies it back */
static void mark(uint8_t *d, int s) { d[s] = 1; d[IMG - 1 - s] = (uint8_t)(s * 7 + 1); }
static void restore(int b, const char *k, uint8_t *vmu) { bf_t *f = bfind(&bx[b], k); if (f->have) memcpy(vmu, f->d, IMG); else memset(vmu, 0, IMG); snprintf(bx[b].last, 24, "HDR-0001-%d", sc_slot(k)); }
static void backup(int b, const char *k, const uint8_t *vmu) { bf_t *f = bfind(&bx[b], k); memcpy(f->d, vmu, IMG); f->ver++; f->have = true; bx[b].last[0] = 0; }
static bool has_mark(const uint8_t *d, int s) { return d[s] == 1 && d[IMG - 1 - s] == (uint8_t)(s * 7 + 1); }
static bool somewhere(int s, int nb) {
    for (int b = 0; b < nb; b++) for (int i = 0; i < bx[b].n; i++) if (bx[b].f[i].have && has_mark(bx[b].f[i].d, s)) return true;
    for (int i = 0; i < ncl; i++) if (cl[i].n == IMG && has_mark(cl[i].d, s)) return true;
    return false;
}
static void clean(void) { memset(bx, 0, sizeof bx); memset(cl, 0, sizeof cl); ncl = 0; fail_pm = 0; }

int main(void) {
    char k[SC_KEY], p[SC_PATH]; int did;
    CHECK(sc_key("OPENMENU/SAVES/HDR-0001/SLOT1.VMU", k) && !strcmp(k, "@HDR-0001.SLOT1.VMU"));
    CHECK(sc_key("openmenu/saves/mk-5105950/slot5.vmu", k) && !strcmp(k, "@MK-5105950.SLOT5.VMU"));
    CHECK(sc_path(k, p) && !strcmp(p, "OPENMENU/SAVES/MK-5105950/SLOT5.VMU"));
    const char *no[] = { "OPENMENU/LASTDISC.TXT", "OPENMENU/OPENMENU.CFG", "OPENMENU/SAVES/HDR-0001/TITLE.TXT", "OPENMENU/SAVES/HDR-0001/SLOT6.VMU",
                         "OPENMENU/SAVES/HDR.1/SLOT1.VMU", "OPENMENU/SAVES//SLOT1.VMU", "OPENMENU/SAVES/ABCDEFGHIJKLMN/SLOT1.VMU", "OPENMENU/SAVES/A/B/SLOT1.VMU" };
    for (size_t i = 0; i < sizeof no / sizeof no[0]; i++) CHECK(!sc_key(no[i], k));
    CHECK(!sc_path("@x", p) && !sc_path("@../..SLOT1.VMU", p) && !sc_path("QUAKE3", p) && !sc_path("@hdr-1.SLOT1.VMU", p));
    CHECK(sc_in_play("@HDR-0001.SLOT2.VMU", "HDR-0001-2\r\n", 12) && !sc_in_play("@HDR-0001.SLOT1.VMU", "HDR-0001-2", 10));
    CHECK(sc_in_play("@HDR-0001.SLOT1.VMU", "HDR-0001", 8) && !sc_in_play("@HDR-0001.SLOT1.VMU", "", 0) && !sc_in_play("@HDR-0001.SLOT1.VMU", "HDR-0002-1", 10));
    const char *K = "@HDR-0001.SLOT1.VMU"; uint8_t va[IMG], vb[IMG];

    /* one console after the other: progress moves on, nothing doubles */
    clean(); cs_cpy(bx[0].title, 64, "Sonic Adventure (disc 1)");
    for (int s = 0; s < 40; s++) {
        int b = s & 1;
        CHECK(sync1(b, K, &did) == 0 && did == (s ? SC_DOWN : SC_SAME));
        restore(b, K, va); for (int q = 0; q < s; q++) CHECK(has_mark(va, q));
        mark(va, s); backup(b, K, va);
        CHECK(sync1(b, K, &did) == 0 && did == SC_UP && sync1(b, K, &did) == 0 && did == SC_SAME);
    }
    CHECK(!strcmp(bx[1].title, "Sonic Adventure (disc 1)"));
    CHECK(ncl == 7 && !bfind(&bx[0], "@HDR-0001.SLOT2.VMU")->have);         /* 5 old, the newest, state.txt */

    /* a game runs here while the other console's backup arrives in the cloud: both are kept */
    CHECK(sync1(0, K, &did) == 0); restore(0, K, va); restore(1, K, vb);
    mark(vb, 100); backup(1, K, vb); CHECK(sync1(1, K, &did) == 0 && did == SC_UP);
    CHECK(sync1(0, K, &did) == 0 && did == SC_WAIT);                        /* not under the running game */
    mark(va, 101); backup(0, K, va);
    CHECK(sync1(0, K, &did) == 0 && did == SC_BOTH);
    CHECK(has_mark(bfind(&bx[0], K)->d, 101) && has_mark(bfind(&bx[0], "@HDR-0001.SLOT2.VMU")->d, 100));
    /* the Dreamcast uses the card: not now, and nothing changed */
    bx[1].used = true; CHECK(sync1(1, K, &did) == -3); bx[1].used = false; CHECK(sync1(1, K, &did) == 0 && did == SC_DOWN);
    /* no slot free: the other image stays in the cloud */
    clean();
    for (int s = 2; s <= 5; s++) { char q[SC_KEY]; sc_with_slot(K, s, q); memset(va, s, IMG); backup(0, q, va); }
    memset(va, 0, IMG); mark(va, 1); backup(0, K, va); memset(vb, 0, IMG); mark(vb, 2); backup(1, K, vb);
    CHECK(sync1(1, K, &did) == 0 && did == SC_UP && sync1(0, K, &did) == 0 && did == SC_BOTH && somewhere(2, 1));

    /* at random, with a network that breaks: no session's result is ever gone everywhere at once */
    int rounds = 0, both = 0;
    for (int seed = 0; seed < 3000; seed++) {
        clean(); srand((unsigned)seed); fail_pm = 60;
        bool play[2] = { false, false }; uint8_t vm[2][IMG]; int s = 0;
        for (int i = 0; i < 14; i++) {
            int b = rand() & 1;
            switch (rand() % 3) {
            case 0: if (!play[b]) { restore(b, K, vm[b]); play[b] = true; } break;
            case 1: if (play[b]) { mark(vm[b], s++); backup(b, K, vm[b]); play[b] = false; } break;
            default: if (sync1(b, K, &did) == 0 && did == SC_BOTH) both++;
            }
        }
        for (int q = 0; q < s; q++) if (!somewhere(q, 2)) { printf("seed %d: session %d is lost\n", seed, q); fails++; }
        rounds++;
        /* the network is back, nobody plays: both end with the same first slot */
        fail_pm = 0; for (int b = 0; b < 2; b++) if (play[b]) { mark(vm[b], s++); backup(b, K, vm[b]); }
        for (int t = 0; t < 6; t++) sync_box(t & 1);
        bf_t *a = bfind(&bx[0], K), *z = bfind(&bx[1], K);
        if (a->have != z->have || (a->have && memcmp(a->d, z->d, IMG))) { printf("seed %d: the consoles differ\n", seed); fails++; }
        for (int q = 0; q < s; q++) if (!somewhere(q, 2)) { printf("seed %d: session %d is lost at the end\n", seed, q); fails++; }
        if (fails > 10) break;
    }
    printf(fails ? "svmucloud: %d failures\n" : "svmucloud: all ok (two consoles and one cloud: progress moves on, a running game's slot is left alone, both of two results are kept; %d random runs with broken uploads, %d double results)\n", fails ? fails : rounds, both);
    return fails != 0;
}
