/* The cable's firmware over the link (fwup_model.h): both ends over a link that loses and delays
   packets, a flash that behaves as NOR flash (a program only clears bits, an erase sets a sector),
   the copy over the program, and the image out of a .uf2.
   gcc -O2 -Wall -o /tmp/t test_fwup.c && /tmp/t [file.uf2] */
#include <stdlib.h>
#include <stdio.h>
#include "../fwup_model.h"

static int checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

#define FLASH (2u * 1024u * 1024u)
static uint8_t flash[FLASH];
static int erases, programs, bad_programs;
static void f_erase(void *c, uint32_t off) { (void)c; CHECK(off % FWUP_SECTOR == 0 && off < FLASH); memset(flash + off, 0xFF, FWUP_SECTOR); erases++; }
static void f_program(void *c, uint32_t off, const uint8_t *p, uint32_t n) {
    (void)c; CHECK(off % FWUP_PAGE == 0 && n % FWUP_PAGE == 0 && off + n <= FLASH);
    for (uint32_t i = 0; i < n; i++) { if ((flash[off + i] & p[i]) != p[i]) bad_programs++; flash[off + i] &= p[i]; }
    programs++;
}
static const uint8_t *f_read(void *c, uint32_t off) { (void)c; return flash + off; }
static const fwup_flash_t FL = { f_erase, f_program, f_read, NULL };

/* a link: FIFO, each packet lost with probability loss_pct, delivered after delay_us */
typedef struct { uint8_t d[FWUP_BLOCK + 16]; size_t n; uint64_t at; } pkt_t;
#define Q 64
typedef struct { pkt_t p[Q]; int r, w; } q_t;
static int loss_pct;
static void q_put(q_t *q, const uint8_t *d, size_t n, uint64_t at) {
    if (rand() % 100 < loss_pct) return;
    CHECK(q->w - q->r < Q);
    pkt_t *p = &q->p[q->w++ % Q]; memcpy(p->d, d, n); p->n = n; p->at = at;
}
static pkt_t *q_get(q_t *q, uint64_t now) { if (q->r == q->w || q->p[q->r % Q].at > now) return NULL; return &q->p[q->r++ % Q]; }

static uint8_t buf4k[FWUP_SECTOR];

/* one whole update; returns the sender's end phase */
static int run(const uint8_t *img, uint32_t size, int loss, uint64_t cable_us_per_msg, uint32_t *resent, bool *copied) {
    loss_pct = loss;
    fwup_send_t s; fwup_send_init(&s, img, size);
    fwup_cable_t c; memset(&c, 0, sizeof c);
    q_t to_cable = { 0 }, to_esp = { 0 };
    uint64_t now = 0, cable_busy_until = 0;
    uint8_t m[FWUP_BLOCK + 16], a[16];
    *copied = false;
    for (int step = 0; step < 2000000 && s.phase < FWS_DONE; step++) {
        size_t k = fwup_send_next(&s, m, now);
        if (k) q_put(&to_cable, m, k, now + 300);
        if (now >= cable_busy_until) {
            pkt_t *p = q_get(&to_cable, now);
            if (p) {
                size_t r = fwup_cable_rx(&c, &FL, p->d, p->n, a);
                cable_busy_until = now + cable_us_per_msg + (p->d[0] == 'D' && fwup_rd32(p->d + 1) % FWUP_SECTOR == 0 ? 45000 : 0);
                if (r) q_put(&to_esp, a, r, cable_busy_until + 300);
                if (c.go) {                                   /* the cable: answer out, then copy and restart */
                    *copied = fwup_copy(&FL, &c, buf4k);
                    c.go = false;
                }
            }
        }
        pkt_t *p = q_get(&to_esp, now);
        if (p) fwup_send_rx(&s, p->d, p->n);
        now += 100;
    }
    *resent = s.resent;
    return s.phase;
}

/* a .uf2 of img (RP2040 family, 256 bytes per block) */
static size_t make_uf2(const uint8_t *img, uint32_t size, uint8_t *out) {
    uint32_t nb = (size + 255) / 256;
    for (uint32_t i = 0; i < nb; i++) {
        uint8_t *b = out + i * 512; memset(b, 0, 512);
        fwup_le32(b, 0x0A324655u); fwup_le32(b + 4, 0x9E5D5157u); fwup_le32(b + 8, 0x2000);
        fwup_le32(b + 12, 0x10000000u + i * 256); fwup_le32(b + 16, 256); fwup_le32(b + 20, i); fwup_le32(b + 24, nb);
        fwup_le32(b + 28, 0xE48BFF56u);
        uint32_t k = size - i * 256 < 256 ? size - i * 256 : 256;
        memcpy(b + 32, img + i * 256, k);
        fwup_le32(b + 508, 0x0AB16F30u);
    }
    return nb * 512;
}

/* a boot2 that the boot ROM accepts */
static void sign_boot2(uint8_t *img) {
    uint32_t c = 0xFFFFFFFFu;
    for (int i = 0; i < 252; i++) { c ^= (uint32_t)img[i] << 24; for (int k = 0; k < 8; k++) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : c << 1; }
    fwup_le32(img + 252, c);
}

int main(int argc, char **argv) {
    static uint8_t img[300 * 1024], old[FWUP_STAGE];
    srand(7);

    /* the image out of a .uf2: the real firmware when given, else a made-up one */
    static uint8_t uf2[700 * 1024];
    size_t un = 0;
    uint32_t want_size = 110468;
    if (argc > 1) { FILE *f = fopen(argv[1], "rb"); CHECK(f); un = fread(uf2, 1, sizeof uf2, f); fclose(f); }
    else {
        for (uint32_t i = 0; i < want_size; i++) img[i] = (uint8_t)(rand() >> 3);
        sign_boot2(img);
        un = make_uf2(img, want_size, uf2);
    }
    static uint8_t built[FWUP_MAX];
    fwup_img_t m = { .img = built, .cap = sizeof built };
    for (size_t i = 0; i + 512 <= un; i += 512) {
        const uint8_t *b = uf2 + i;
        CHECK(fwup_rd32(b) == 0x0A324655u && fwup_rd32(b + 28) == 0xE48BFF56u);
        fwup_img_block(&m, fwup_rd32(b + 12), b + 32, fwup_rd32(b + 16));
    }
    CHECK(fwup_img_check(&m) == NULL);
    CHECK(m.size % FWUP_PAGE == 0);
    if (argc <= 1) CHECK(!memcmp(built, img, want_size));
    printf("image: %lu bytes from %lu UF2 blocks%s\n", (unsigned long)m.size, (unsigned long)m.blocks, argc > 1 ? " (the real firmware)" : "");
    /* a damaged boot2 is refused before anything is sent */
    { fwup_img_t b2 = m; static uint8_t cp[FWUP_MAX]; memcpy(cp, built, m.size); b2.img = cp; cp[10] ^= 1; CHECK(fwup_img_check(&b2) != NULL); }
    /* a block beyond the image room */
    { fwup_img_t b3 = { .img = img, .cap = 4096 }; uint8_t z[256] = { 0 }; fwup_img_block(&b3, 0x10000000u + 8192, z, 256); CHECK(b3.bad && fwup_img_check(&b3)); }

    /* the update: clean link, lossy link, a slow cable */
    int losses[] = { 0, 3, 20 };
    for (unsigned li = 0; li < 3; li++) {
        for (uint32_t i = 0; i < FLASH; i++) flash[i] = (uint8_t)(i * 31 + 7);          /* old program and old data above */
        memcpy(old, flash, sizeof old);
        uint32_t resent; bool copied;
        erases = programs = bad_programs = 0;
        int ph = run(built, m.size, losses[li], 2000, &resent, &copied);

        CHECK(ph == FWS_DONE && copied && bad_programs == 0);
        CHECK(!memcmp(flash, built, m.size));                                              /* the program is the new one */
        CHECK(!memcmp(flash + FWUP_STAGE, built, m.size));                                 /* and the kept copy */
        uint32_t end = (m.size + FWUP_SECTOR - 1) / FWUP_SECTOR * FWUP_SECTOR;
        for (uint32_t i = end; i < FWUP_STAGE; i++) CHECK(i >= sizeof old || flash[i] == old[i]);   /* nothing else touched */
        printf("loss %d%%: done, %d erases, %d programs, %lu messages sent again\n", losses[li], erases, programs, (unsigned long)resent);
        if (losses[li]) CHECK(resent > 0);
    }

    /* the cable restarted half way (its state gone): the ESP32 stops, the program is untouched */
    {
        for (uint32_t i = 0; i < FLASH; i++) flash[i] = (uint8_t)(i * 31 + 7);
        memcpy(old, flash, sizeof old);
        fwup_send_t s; fwup_send_init(&s, built, m.size);
        fwup_cable_t c = { 0 };
        uint8_t msg[FWUP_BLOCK + 16], a[16];
        uint64_t now = 0;
        int sent = 0;
        while (s.phase < FWS_DONE && now < 100000000) {
            size_t k = fwup_send_next(&s, msg, now);
            if (k) {
                if (++sent == 40) memset(&c, 0, sizeof c);                         /* restart */
                size_t r = fwup_cable_rx(&c, &FL, msg, k, a);
                if (r) fwup_send_rx(&s, a, r);
            }
            now += 1000;
        }
        CHECK(s.phase == FWS_FAILED && strstr(s.err, "lost the transfer"));
        CHECK(!memcmp(flash, old, FWUP_STAGE));                                            /* the running program as it was */
    }

    /* a block damaged in the cable's flash: the check before the copy refuses, no copy */
    {
        fwup_cable_t c = { 0 };
        uint8_t msg[FWUP_BLOCK + 16], a[16];
        for (uint32_t i = 0; i < FLASH; i++) flash[i] = 0x11;
        fwup_send_t s; fwup_send_init(&s, built, m.size);
        uint64_t now = 0;
        while (s.phase < FWS_DONE && now < 100000000) {
            size_t k = fwup_send_next(&s, msg, now);
            if (k) {
                if (msg[0] == 'E') flash[FWUP_STAGE + 5000] ^= 0x40;                      /* a bit flipped after it was checked */
                size_t r = fwup_cable_rx(&c, &FL, msg, k, a);
                if (r) fwup_send_rx(&s, a, r);
            }
            now += 1000;
        }
        CHECK(s.phase == FWS_FAILED && strstr(s.err, "does not match"));
        CHECK(!c.go && flash[0] == 0x11);
        /* 'G' without a good check is refused */
        uint8_t g = 'G'; size_t r = fwup_cable_rx(&c, &FL, &g, 1, a);
        CHECK(r == 2 && a[1] == FWUP_E_STATE && !c.go);
    }

    /* the cable refuses what is too big; blocks outside the image */
    {
        fwup_cable_t c = { 0 }; uint8_t msg[16], a[16];
        msg[0] = 'B'; fwup_le32(msg + 1, FWUP_MAX + 1); fwup_le32(msg + 5, 0);
        CHECK(fwup_cable_rx(&c, &FL, msg, 9, a) == 2 && a[1] == FWUP_E_SIZE);
        fwup_le32(msg + 1, 4096);
        CHECK(fwup_cable_rx(&c, &FL, msg, 9, a) == 2 && a[1] == FWUP_OK);
        static uint8_t d[5 + FWUP_BLOCK]; d[0] = 'D'; fwup_le32(d + 1, 4096); memset(d + 5, 0, FWUP_BLOCK);
        CHECK(fwup_cable_rx(&c, &FL, d, 5 + FWUP_BLOCK, a) == 6 && a[5] == FWUP_E_RANGE);
        fwup_le32(d + 1, 512);
        CHECK(fwup_cable_rx(&c, &FL, d, 5 + 256, a) == 6 && a[5] == FWUP_E_RANGE);         /* not on a block boundary */
    }

    printf("fwup: all ok (%d checks)\n", checks);
    return 0;
}
