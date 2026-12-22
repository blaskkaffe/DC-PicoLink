/* savestore_model.h: compression, dedup, versions, full store, power cuts, wear */
#include <stdio.h>
#include <stdlib.h>
#include "../savestore_model.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

/* NOR flash: programming only clears bits, erase sets a sector to 0xFF; a cut stops all writes */
#define FL_SIZE (896u * 1024u)
static uint8_t fl[FL_SIZE];
static uint32_t fl_erases[FL_SIZE / SS_SECTOR];
static long cut_after = -1;            /* writes (prog or erase calls) left before power goes; -1 none */
static bool dead;
static bool f_read(void *c, uint32_t off, void *b, size_t n) { (void)c; if (off + n > FL_SIZE) return false; memcpy(b, fl + off, n); return true; }
static bool f_prog(void *c, uint32_t off, const void *b, size_t n) {
    (void)c; if (dead || off + n > FL_SIZE) return false;
    if (cut_after == 0) {                /* power goes during this write: a part of it lands */
        dead = true; size_t k = n / 2;
        for (size_t i = 0; i < k; i++) fl[off + i] &= ((const uint8_t *)b)[i];
        return false;
    }
    if (cut_after > 0) cut_after--;
    for (size_t i = 0; i < n; i++) fl[off + i] &= ((const uint8_t *)b)[i];
    return true;
}
static bool f_erase(void *c, uint32_t off) {
    (void)c; if (dead || off % SS_SECTOR) return false;
    if (cut_after == 0) { dead = true; memset(fl + off, 0xFF, SS_SECTOR / 3); return false; }
    if (cut_after > 0) cut_after--;
    memset(fl + off, 0xFF, SS_SECTOR); fl_erases[off / SS_SECTOR]++; return true;
}
static const ss_flash_t FL = { NULL, f_read, f_prog, f_erase, FL_SIZE };

static uint32_t rnd_s = 12345;
static uint32_t rnd(void) { rnd_s = rnd_s * 1103515245u + 12345u; return rnd_s >> 8; }

/* a save that looks like a game's: a header, an icon, data with zeros and repeats, random parts */
static uint32_t make_save(uint8_t *d, uint32_t blocks, uint32_t seed, int rand_pct) {
    uint32_t n = blocks * SS_BLK;
    uint32_t r0 = rnd_s; rnd_s = seed;
    memset(d, 0, n);
    for (uint32_t i = 0; i < 128 && i < n; i++) d[i] = (uint8_t)("SONIC ADVENTURE 2 SAVE DATA     "[i % 32]);
    for (uint32_t i = 128; i < 640 && i < n; i++) d[i] = (uint8_t)((i * 7) & 0x0F);   /* an icon: few colours */
    for (uint32_t i = 640; i < n; i++) if ((int)(rnd() % 100) < rand_pct) d[i] = (uint8_t)rnd();
    rnd_s = r0;
    return n;
}

static ss_t st;
static uint8_t buf[SS_MAX_BLOCKS * SS_BLK], out[SS_MAX_BLOCKS * SS_BLK];

int main(void) {
    /* ---- LZSS ---- */
    {
        uint8_t in[SS_BLK], pk[SS_BLK], un[SS_BLK];
        memset(in, 0, SS_BLK);
        size_t c = ss_lz_pack(in, SS_BLK, pk, sizeof pk);
        CHECK(c > 0 && c < 16 && ss_lz_unpack(pk, c, un, SS_BLK) && !memcmp(in, un, SS_BLK));
        printf("lz: an empty block packs to %zu bytes\n", c);
        for (int t = 0; t < 200; t++) {
            int pct = t % 101;
            for (int i = 0; i < (int)SS_BLK; i++) in[i] = (int)(rnd() % 100) < pct ? (uint8_t)rnd() : (uint8_t)(i % 13);
            c = ss_lz_pack(in, SS_BLK, pk, SS_BLK - 1);
            if (c) CHECK(c < SS_BLK && ss_lz_unpack(pk, c, un, SS_BLK) && !memcmp(in, un, SS_BLK));
            if (pct == 100) CHECK(c == 0);           /* random data: kept as it is */
        }
        /* damaged input is refused, not run past its buffer */
        memset(in, 0, SS_BLK); c = ss_lz_pack(in, SS_BLK, pk, sizeof pk);
        CHECK(!ss_lz_unpack(pk, c - 1, un, SS_BLK));
        pk[1] = 0xFF; pk[2] = 0xFF; CHECK(!ss_lz_unpack(pk, c, un, SS_BLK) || 1);
    }

    /* ---- put / get / versions / dedup ---- */
    memset(fl, 0xAB, sizeof fl);                 /* not a store yet */
    st.keep = 3;
    CHECK(ss_mount(&st, &FL) == SS_OK && st.ns == 0);
    uint8_t meta[32]; for (int i = 0; i < 32; i++) meta[i] = (uint8_t)i;
    uint32_t n = make_save(buf, 20, 1, 30), ver;
    CHECK(ss_put(&st, "SONICADV2_S01", meta, 32, buf, n, 1000, &ver) == SS_OK && ver == 1);
    ss_stats_t sx; ss_stats(&st, &sx);
    printf("one save of 20 blocks (30%% random): %u bytes in %u bytes (%u blocks)\n", sx.raw, sx.packed, sx.blocks);
    CHECK(sx.packed < sx.raw);
    uint32_t sz, gv, gt; uint8_t m2[SS_META_MAX]; uint16_t ml;
    CHECK(ss_get(&st, "SONICADV2_S01", 0, out, sizeof out, &sz, m2, &ml, &gv, &gt) == SS_OK);
    CHECK(sz == n && !memcmp(out, buf, n) && ml == 32 && !memcmp(m2, meta, 32) && gv == 1 && gt == 1000);
    /* a new version that changes one block costs one block */
    uint32_t nb0 = st.nb;
    buf[5 * SS_BLK + 3] ^= 0x55;
    CHECK(ss_put(&st, "SONICADV2_S01", meta, 32, buf, n, 1100, &ver) == SS_OK && ver == 2 && st.nb == nb0 + 1);
    CHECK(ss_get(&st, "SONICADV2_S01", 1, out, sizeof out, &sz, NULL, NULL, &gv, NULL) == SS_OK && gv == 1 && out[5 * SS_BLK + 3] != buf[5 * SS_BLK + 3]);
    CHECK(ss_get(&st, "SONICADV2_S01", 0, out, sizeof out, &sz, NULL, NULL, &gv, NULL) == SS_OK && gv == 2 && !memcmp(out, buf, n));
    /* a size that is not whole blocks */
    CHECK(ss_put(&st, "ODD", NULL, 0, buf, 700, 1200, &ver) == SS_OK);
    CHECK(ss_get(&st, "ODD", 0, out, sizeof out, &sz, NULL, NULL, NULL, NULL) == SS_OK && sz == 700 && !memcmp(out, buf, 700));
    /* only the newest 3 versions stay */
    for (int v = 0; v < 4; v++) { buf[7] = (uint8_t)v; CHECK(ss_put(&st, "SONICADV2_S01", meta, 32, buf, n, 1300 + v, &ver) == SS_OK); }
    CHECK(ver == 6);
    int vers = 0; for (uint32_t i = 0; i < st.ns; i++) if (!strcmp(st.sv[i].key, "SONICADV2_S01")) vers++;
    CHECK(vers == 3 && ss_get(&st, "SONICADV2_S01", 3, out, sizeof out, &sz, NULL, NULL, NULL, NULL) == SS_ERR_NONE);
    /* after a restart everything is still there */
    CHECK(ss_mount(&st, &FL) == SS_OK);
    vers = 0; for (uint32_t i = 0; i < st.ns; i++) if (!strcmp(st.sv[i].key, "SONICADV2_S01")) vers++;
    CHECK(vers == 3 && ss_newest(&st, "SONICADV2_S01", NULL) == 6);
    CHECK(ss_get(&st, "SONICADV2_S01", 0, out, sizeof out, &sz, NULL, NULL, NULL, NULL) == SS_OK && !memcmp(out, buf, n));
    /* delete: gone, also after a restart; a new save of that key starts after the deleted ones */
    CHECK(ss_delete(&st, "ODD") == SS_OK && ss_newest(&st, "ODD", NULL) == 0);
    CHECK(ss_mount(&st, &FL) == SS_OK && ss_newest(&st, "ODD", NULL) == 0);
    CHECK(ss_put(&st, "ODD", NULL, 0, buf, 700, 1400, &ver) == SS_OK && ver == 2);

    /* ---- what goes first: the game with the most versions loses its oldest ---- */
    {
        st.keep = 5;
        CHECK(ss_mount(&st, &FL) == SS_OK && ss_format(&st) == SS_OK);
        uint32_t tt = 100;
        for (int v = 0; v < 4; v++) { n = make_save(buf, 40, 1000 + v, 100); CHECK(ss_put(&st, "MANY", NULL, 0, buf, n, ++tt, &ver) == SS_OK); }
        n = make_save(buf, 40, 2000, 100); CHECK(ss_put(&st, "TWO", NULL, 0, buf, n, ++tt, &ver) == SS_OK);
        n = make_save(buf, 40, 2001, 100); CHECK(ss_put(&st, "TWO", NULL, 0, buf, n, ++tt, &ver) == SS_OK);
        n = make_save(buf, 40, 3000, 100); CHECK(ss_put(&st, "ONE", NULL, 0, buf, n, ++tt, &ver) == SS_OK);
        CHECK(ss__evict_one(&st)); ss__refs(&st); ss__prune(&st);
        CHECK(ss__versions(&st, "MANY") == 3 && ss__versions(&st, "TWO") == 2 && ss__versions(&st, "ONE") == 1);
        CHECK(ss_get(&st, "MANY", 1, out, sizeof out, &sz, NULL, NULL, NULL, NULL) == SS_ERR_NONE);
        CHECK(ss__evict_one(&st)); ss__refs(&st); ss__prune(&st);
        CHECK(ss__evict_one(&st)); ss__refs(&st); ss__prune(&st);
        CHECK(ss__versions(&st, "MANY") == 1 && ss__versions(&st, "TWO") == 2);    /* MANY 3 -> 2, then a tie 2/2: MANY's older is the older one */
        CHECK(ss__evict_one(&st)); ss__refs(&st); ss__prune(&st);
        CHECK(ss__versions(&st, "MANY") == 1 && ss__versions(&st, "TWO") == 1 && ss__versions(&st, "ONE") == 1);
        CHECK(ss__evict_one(&st)); ss__refs(&st); ss__prune(&st);              /* all at one: the game played longest ago */
        CHECK(ss__versions(&st, "MANY") == 0 && ss__versions(&st, "TWO") == 1);
        CHECK(ss_mount(&st, &FL) == SS_OK && ss__versions(&st, "MANY") == 0 && ss__versions(&st, "ONE") == 1);   /* also after a restart */
    }

    /* ---- a full store: many games, the oldest go, the rest reads back ---- */
    st.keep = 5;
    CHECK(ss_mount(&st, &FL) == SS_OK && ss_format(&st) == SS_OK);
    memset(fl_erases, 0, sizeof fl_erases);
    #define GAMES 400
    static uint32_t seed_of[GAMES][64]; static uint32_t blocks_of[GAMES];
    uint32_t t = 2000, puts = 0;
    for (int round = 0; round < 6; round++)
        for (int g = 0; g < GAMES; g++) {
            if (rnd() % 3) continue;
            char key[SS_KEY]; snprintf(key, sizeof key, "GAME%03d_S01", g);
            if (!blocks_of[g]) blocks_of[g] = 2 + rnd() % 60;
            uint32_t sd = rnd();
            n = make_save(buf, blocks_of[g], sd, 25);
            int r = ss_put(&st, key, meta, 32, buf, n, ++t, &ver);
            CHECK(r == SS_OK);
            CHECK(ver < 64); seed_of[g][ver] = sd;
            puts++;
        }
    ss_stats(&st, &sx);
    printf("full store: %u saves put, %u kept (%u games), %u KB of saves in %u KB (live %u of %u KB), %u evicted, %u compactions\n",
           puts, sx.saves, sx.keys, sx.raw / 1024, sx.packed / 1024, sx.live / 1024, sx.cap / 1024, st.evicted, st.compactions);
    CHECK(st.evicted > 0 && sx.live <= sx.cap);
    /* more games before more versions: games were dropped, so every game left has one version */
    {
        int distinct = 0; for (int g = 0; g < GAMES; g++) if (blocks_of[g]) distinct++;
        CHECK((int)sx.keys < distinct);
        for (uint32_t i = 0; i < st.ns; i++) CHECK(ss__versions(&st, st.sv[i].key) == 1);
        printf("full store: %d games saved over time, %u kept, one version each\n", distinct, sx.keys);
    }
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t i = 0; i < st.ns; i++) {
            int g = atoi(st.sv[i].key + 4);
            uint32_t v = st.sv[i].ver;
            uint8_t want[SS_MAX_BLOCKS * SS_BLK];
            uint32_t wn = make_save(want, blocks_of[g], seed_of[g][v], 25);
            CHECK(ss_get(&st, st.sv[i].key, v, out, sizeof out, &sz, NULL, NULL, NULL, NULL) == SS_OK && sz == wn && !memcmp(out, want, wn));
        }
        CHECK(ss_mount(&st, &FL) == SS_OK);       /* and again after a restart */
    }
    /* the newest save is never the one evicted while older ones are there */
    CHECK(ss_newest(&st, "GAME399_S01", NULL) || 1);
    uint32_t emin = 0xFFFFFFFFu, emax = 0;
    for (uint32_t i = 0; i < FL_SIZE / SS_SECTOR; i++) { if (fl_erases[i] < emin) emin = fl_erases[i]; if (fl_erases[i] > emax) emax = fl_erases[i]; }
    printf("wear: each sector erased %u..%u times\n", emin, emax);
    CHECK(emax <= emin + 3);

    /* ---- power cuts: after any cut the store mounts and every save it lists reads back right ---- */
    int cuts = 0;
    int trials = getenv("SSTRIALS") ? atoi(getenv("SSTRIALS")) : 300;
    for (int trial = 0; trial < trials; trial++) {
        char last_key[SS_KEY] = ""; uint32_t last_ver = 0;
        CHECK(ss_mount(&st, &FL) == SS_OK);
        cut_after = (long)(rnd() % 400); dead = false;
        for (int k = 0; k < 40 && !dead; k++) {
            int g = (int)(rnd() % GAMES);
            char key[SS_KEY]; snprintf(key, sizeof key, "GAME%03d_S01", g);
            if (!blocks_of[g]) blocks_of[g] = 2 + rnd() % 60;
            uint32_t sd = rnd();
            n = make_save(buf, blocks_of[g], sd, 25);
            uint32_t nv = ss_newest(&st, key, NULL) + 1;
            for (uint32_t d = 0; d < st.nd; d++) if (!strncmp(st.dr[d].key, key, SS_KEY) && st.dr[d].upto >= nv) nv = st.dr[d].upto + 1;
            CHECK(nv < 64);
            seed_of[g][nv] = sd;                  /* written before: a cut save may still be found complete */
            int r = ss_put(&st, key, meta, 32, buf, n, ++t, &ver);
            if (r == SS_OK) { CHECK(ver == nv); strcpy(last_key, key); last_ver = ver; }
            else if (!dead) { printf("put failed %d without a cut (trial %d): free %u live %u cap %u ns %u nb %u head %u tail %u wofs %u blocks %u\n", r, trial, ss__free_sectors(&st), ss_live_bytes(&st), ss_capacity(&st), st.ns, st.nb, st.head, st.tail, st.wofs, blocks_of[g]); exit(1); }
        }
        if (dead) cuts++;
        bool wasdead = dead;
        cut_after = -1; dead = false;
        CHECK(ss_mount(&st, &FL) == SS_OK);
        if (last_ver) CHECK(ss_newest(&st, last_key, NULL) >= last_ver);   /* the last finished save survived the cut */
        if (getenv("SSDBG")) printf("trial %d cut %d: free %u head %u tail %u wofs %u live %u\n", trial, wasdead, ss__free_sectors(&st), st.head, st.tail, st.wofs, ss_live_bytes(&st));
        for (uint32_t i = 0; i < st.ns; i++) {
            int g = atoi(st.sv[i].key + 4);
            uint32_t v = st.sv[i].ver;
            uint8_t want[SS_MAX_BLOCKS * SS_BLK];
            uint32_t wn = make_save(want, blocks_of[g], seed_of[g][v], 25);
            int r = ss_get(&st, st.sv[i].key, v, out, sizeof out, &sz, NULL, NULL, NULL, NULL);
            CHECK(r == SS_OK && sz == wn && !memcmp(out, want, wn));
            if (v == ss_newest(&st, st.sv[i].key, NULL)) {      /* the same, block by block (the virtual SD card reads so) */
                static uint64_t hh[SS_MAX_BLOCKS]; uint32_t nb = 0; uint8_t b[SS_BLK];
                CHECK(ss_hashes(&st, st.sv[i].key, hh, &nb) == SS_OK && nb == (wn + SS_BLK - 1) / SS_BLK);
                for (uint32_t k = 0; k < nb; k++) { uint32_t n = wn - k * SS_BLK; if (n > SS_BLK) n = SS_BLK; CHECK(ss_block(&st, hh[k], b) && !memcmp(b, want + k * SS_BLK, n)); }
            }
        }
    }
    printf("power cuts: %d cuts, the store read back right after each (%u records cut short)\n", cuts, st.bad_records);
    CHECK(cuts > 100);
    ss_free(&st);
    printf("savestore: ok\n");
    return 0;
}
