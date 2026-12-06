/* Link framing test: random frames through encode/decode, with byte-stream
 * splitting, line noise between frames and corrupted frames that must be dropped. */
#include "../lib/link.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static uint8_t want[LINK_MAX_PAYLOAD];
static size_t want_len;
static uint8_t want_type;
static int got_ok, got_bad;

static void on_frame(void *u, uint8_t type, const uint8_t *p, size_t n)
{
    (void)u;
    if (type == want_type && n == want_len && memcmp(p, want, n) == 0) got_ok++;
    else got_bad++;
}

int main(void)
{
    link_dec_t d;
    link_dec_init(&d);
    uint8_t wire[LINK_MAX_WIRE];
    srand(1);
    int sent = 0, corrupted = 0;
    for (int it = 0; it < 20000; it++) {
        want_type = (uint8_t)(rand() & 0xFF);
        want_len = (size_t)(rand() % (LINK_MAX_PAYLOAD + 1));
        for (size_t i = 0; i < want_len; i++) want[i] = (uint8_t)(rand() % 4 == 0 ? 0x7E + rand() % 2 : rand());
        size_t n = link_encode(want_type, want, want_len, wire);
        bool corrupt = rand() % 10 == 0;
        if (corrupt) { wire[1 + rand() % (n - 2)] ^= (uint8_t)(1 + rand() % 255); corrupted++; }
        else sent++;
        /* feed in random-size pieces */
        size_t o = 0;
        while (o < n) {
            size_t k = 1 + (size_t)(rand() % 40);
            if (o + k > n) k = n - o;
            link_dec_feed(&d, wire + o, k, on_frame, NULL);
            o += k;
        }
        /* idle garbage without flags between frames must be ignored */
        uint8_t junk[3] = { 0x11, 0x22, 0x33 };
        if (rand() % 5 == 0) link_dec_feed(&d, junk, 3, on_frame, NULL);
    }
    printf("sent %d good frames (+%d corrupted): decoded %d ok, %d wrong, %u crc errors\n",
           sent, corrupted, got_ok, got_bad, (unsigned)d.crc_errors);
    /* a corrupted frame may (rarely) become two frames or vanish; it must never be accepted as wrong data */
    bool ok = got_ok == sent && got_bad == 0;
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
