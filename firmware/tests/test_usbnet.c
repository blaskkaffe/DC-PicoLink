/* usbnet_model.h: W5500 traffic goes to USB only when the computer there answers DHCP. */
#include <stdio.h>
#include "usbnet_model.h"

static int bad;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); bad++; } } while (0)
static const uint8_t MAC[6] = { 0x02, 0xDC, 0x50, 0x4C, 0x00, 0x01 };

/* a computer's OFFER to frame q (as dnsmasq sends it: broadcast, our xid and MAC) */
static size_t offer(const uint8_t *q, uint8_t *f) {
    memcpy(f, q, UN_FRAME_LEN);
    memcpy(f + 6, "\x0a\x0b\x0c\x0d\x0e\x0f", 6);
    uint8_t *ip = f + 14, *udp = ip + 20, *b = udp + 8;
    ip[12] = 192; ip[13] = 168; ip[14] = 98; ip[15] = 1;
    udp[1] = 67; udp[3] = 68; b[0] = 2;
    b[16] = 192; b[17] = 168; b[18] = 98; b[19] = 2;      /* yiaddr */
    b[242] = 2;                                           /* DHCPOFFER */
    return UN_FRAME_LEN;
}

int main(void) {
    un_t u; un_init(&u, MAC, 0x1234);
    uint8_t q[UN_FRAME_LEN], a[UN_FRAME_LEN];
    /* the DISCOVER is well formed */
    CHECK(un_step(&u, true, false, true, 0), "mounted: ask at once");
    size_t n = un_discover(&u, q); un_sent(&u, 0);
    CHECK(n == UN_FRAME_LEN && q[0] == 0xFF && !memcmp(q + 6, MAC, 6) && q[23] == 17, "broadcast UDP from our MAC");
    CHECK(un__sum(q + 14, 20) == 0, "IP header checksum");
    CHECK(q[35] == 68 && q[37] == 67 && q[42] == 1 && q[52] == 0x80 && !memcmp(q + 70, MAC, 6), "BOOTP request, broadcast flag, chaddr");
    CHECK(q[278] == 99 && q[279] == 130 && q[282] == 53 && q[284] == 1, "magic cookie, DHCPDISCOVER");
    /* a laptop that only powers the cable: never answers -> the ESP32 */
    uint32_t t = 0;
    for (; t <= 60000; t += 100) if (un_step(&u, true, false, true, t)) { un_discover(&u, q); un_sent(&u, t); }
    CHECK(!u.to_usb, "silent computer, ESP32 linked: W5500 goes to the ESP32");
    CHECK(u.probes >= 12 && u.probes <= 14, "asked every 5 s");
    /* the same, without an ESP32: USB is the only way, as before */
    un_t v; un_init(&v, MAC, 1);
    un_step(&v, true, false, false, 0);
    CHECK(v.to_usb, "no ESP32: USB as before");
    /* a DreamPi: answers -> USB */
    if (un_step(&u, true, false, true, t)) { un_discover(&u, q); un_sent(&u, t); }
    else { u.last_probe = t - UN_PROBE_MS; CHECK(un_step(&u, true, false, true, t), "due"); un_discover(&u, q); un_sent(&u, t); }
    offer(q, a);
    CHECK(un_is_answer(&u, a, sizeof a), "the OFFER is recognised");
    un_answer(&u, t);
    un_step(&u, true, false, true, t + 10);
    CHECK(u.to_usb, "computer answers DHCP: W5500 goes to USB");
    /* answers to someone else's question are not ours */
    uint8_t o[UN_FRAME_LEN]; memcpy(o, a, sizeof o); o[42 + 4]++;
    CHECK(!un_is_answer(&u, o, sizeof o), "another xid: not ours");
    memcpy(o, a, sizeof o); o[42 + 28 + 5] ^= 1;
    CHECK(!un_is_answer(&u, o, sizeof o), "another MAC (the Dreamcast's own DHCP): not ours");
    memcpy(o, a, sizeof o); o[42] = 1;
    CHECK(!un_is_answer(&u, o, sizeof o), "a request, not an answer");
    CHECK(!un_is_answer(&u, a, 200), "too short");
    /* an old answer after a new question: not taken (xid moved on) */
    u.last_probe = t; uint32_t t2 = t + UN_RECHECK_MS;
    CHECK(un_step(&u, true, false, true, t2), "recheck after 20 s");
    CHECK(!un_is_answer(&u, a, sizeof a), "the old OFFER does not answer the new question");
    /* the computer stops serving during a game: the game stays on USB until it ends */
    un_sent(&u, t2);
    uint32_t t3 = t + UN_KEEP_MS + 1000;
    un_step(&u, true, true, true, t3);
    CHECK(!u.serving && u.to_usb, "answers stopped, game running: not moved half way");
    un_step(&u, true, false, true, t3 + 100);
    CHECK(!u.to_usb, "game over: to the ESP32");
    /* a game on the ESP32 does not move to USB when the computer starts answering */
    un_t w; un_init(&w, MAC, 7);
    CHECK(un_step(&w, true, true, true, 0), "ask"); un_discover(&w, q); un_sent(&w, 0);
    CHECK(!w.to_usb, "no answer yet: ESP32");
    offer(q, a); CHECK(un_is_answer(&w, a, sizeof a), "answer"); un_answer(&w, 100);
    un_step(&w, true, true, true, 200);
    CHECK(!w.to_usb, "game on the ESP32 stays there");
    un_step(&w, true, false, true, 300);
    CHECK(w.to_usb, "next session: USB");
    /* unplugged during a game on USB: its way is gone, so it moves */
    un_step(&w, false, true, true, 400);
    CHECK(!w.to_usb, "computer unplugged: to the ESP32 at once");
    /* clock wrap */
    un_t z; un_init(&z, MAC, 9);
    un_step(&z, true, false, true, 0xFFFFF000u); un_sent(&z, 0xFFFFF000u);
    CHECK(un_step(&z, true, false, true, 0x00000800u), "the ms clock wraps: asks again after 5 s");
    if (bad) { printf("usbnet: %d failures\n", bad); return 1; }
    printf("usbnet: all ok (silent laptop -> ESP32, DreamPi answers -> USB, no ESP32 -> USB, never moved mid-game, xid/MAC checks)\n");
    return 0;
}
