/* serq_model.h: the queues in front of the Dreamcast's serial line. */
#include <stdio.h>
#include <math.h>
#include <string.h>
#include "serq_model.h"

static int bad;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad++; } } while (0)

static int freed[256], nfreed;
static void drop(void *p) { freed[nfreed++] = (int)(intptr_t)p; }
#define P(n) ((void *)(intptr_t)(n))

/* DCNet over the serial line: an endless stream in 1 KB portions, sent as ppp_srv.c's dcnet_ser_out does
   (10 ms ticks), towards a line at `real` baud (10.125 bits a byte: uart.pio) while the box believes `told`. Returns the most
   that waited on the cable; *busy = the share of the time the line had bytes to send. */
static float stream(float real, float told, bool paced, float *busy) {
    serq_pace_t pc = { 0, 0 };
    real /= 1.0125f; told = serq_stream_baud(told);
    double now = 1e6, q = 0, idle = 0, most = 0, end = now + 300e6;
    while (now < end) {
        for (int done = 0; done < 1024; done += (int)SERQ_STREAM_PIECE) {
            uint32_t w;
            while (paced && !serq_pace_ok(&pc, (uint64_t)now, told, &w)) {
                double t = (floor(now / 10000.0) + serq_ticks(w)) * 10000.0 - now, c = t * real / 10.0 / 1e6;   /* vTaskDelay: to a tick */
                if (c > q) { idle += (c - q) / (real / 10.0) * 1e6; q = 0; } else q -= c;
                now += t;
            }
            serq_pace_sent(&pc, SERQ_STREAM_PIECE); q += SERQ_STREAM_PIECE; if (q > most) most = q;
            double c = 200.0 * real / 10.0 / 1e6; q = q > c ? q - c : 0; now += 200;       /* the link's time for a piece */
        }
        if (!paced && most > 100000) break;
    }
    *busy = (float)(1.0 - idle / 300e6);
    return (float)most;
}

int main(void) {
    /* classification */
    uint8_t udp[28] = { 0x45 }, tcp[40] = { 0x45 }, icmp[28] = { 0x45 }, v6[40] = { 0x60 };
    udp[9] = 17; tcp[9] = 6; icmp[9] = 1; v6[9] = 17;
    CHECK(serq_is_fast(udp, sizeof udp));
    CHECK(serq_is_fast(icmp, sizeof icmp));
    CHECK(!serq_is_fast(tcp, sizeof tcp));
    CHECK(!serq_is_fast(v6, sizeof v6));
    CHECK(!serq_is_fast(udp, 10));

    /* cable hold: 20 ms at the wire rate, within 64..2048 */
    CHECK(serq_hold(115200) == 230);
    CHECK(serq_hold(57600) == 115);
    CHECK(serq_hold(9600) == 64);
    CHECK(serq_hold(1562500) == 2048);
    CHECK(serq_hold(0) == 64);
    CHECK(serq_feed_ok(0) && serq_feed_ok(1023) && !serq_feed_ok(1024));
    /* pacing: what waits on the cable drains at baud/10 bytes per second */
    {
        serq_pace_t pc = { 0, 0 }; uint32_t w = 0;
        CHECK(serq_pace_ok(&pc, 0, 115200, &w));                       /* nothing sent yet */
        serq_pace_sent(&pc, 1000);                                     /* 1000 bytes = 86.8 ms */
        CHECK(!serq_pace_ok(&pc, 0, 115200, &w));
        CHECK(w > 60000 && w < 70000);                                 /* until 230 bytes are left: ~67 ms */
        CHECK(!serq_pace_ok(&pc, 60000, 115200, &w));
        CHECK(serq_pace_ok(&pc, 68000, 115200, &w));
        CHECK(serq_pace_now(&pc, 200000, 115200) == 0.0f);             /* never below zero */
        serq_pace_t pu = { 0, 0 };
        serq_pace_sent(&pu, 500);
        CHECK(!serq_pace_ok(&pu, 1000, 0, &w) && w >= 1000);            /* rate not known: 115200 assumed */
    }

    /* fast goes first; each queue keeps its own order */
    serq_t s; memset(&s, 0, sizeof s);
    serq_put(&s, P(1), 1000, false, drop);
    serq_put(&s, P(2), 100, true, drop);
    serq_put(&s, P(3), 1000, false, drop);
    serq_put(&s, P(4), 100, true, drop);
    uint32_t l;
    CHECK(serq_next(&s, &l) == P(2) && l == 100);
    CHECK(serq_next(&s, &l) == P(4));
    CHECK(serq_next(&s, &l) == P(1) && l == 1000);
    CHECK(serq_next(&s, &l) == P(3));
    CHECK(serq_next(&s, &l) == NULL && serq_empty(&s));
    CHECK(s.fast.bytes == 0 && s.bulk.bytes == 0);

    /* fast full by bytes: the oldest go, the newest stays */
    nfreed = 0;
    for (int i = 1; i <= 4; i++) serq_put(&s, P(i), 1000, true, drop);      /* 4000 > 3072 */
    CHECK(nfreed == 1 && freed[0] == 1 && s.dropped == 1);
    CHECK(s.fast.bytes == 3000);
    serq_put(&s, P(5), 2500, true, drop);                                    /* needs 3 to go */
    CHECK(nfreed == 4 && freed[1] == 2 && freed[2] == 3 && freed[3] == 4);
    CHECK(serq_next(&s, NULL) == P(5) && serq_empty(&s));

    /* fast full by count */
    nfreed = 0; s.dropped = 0;
    for (int i = 0; i < 40; i++) serq_put(&s, P(100 + i), 10, true, drop);
    CHECK(nfreed == 8 && freed[0] == 100 && freed[7] == 107);
    CHECK(serq_next(&s, NULL) == P(108));
    serq_clear(&s, drop);
    CHECK(serq_empty(&s) && nfreed == 8 + 31 && s.fast.bytes == 0);

    /* bulk full: the new one is dropped, the queue keeps its order */
    nfreed = 0;
    for (int i = 1; i <= 6; i++) serq_put(&s, P(i), 1500, false, drop);      /* 9000 > 8192 */
    CHECK(nfreed == 1 && freed[0] == 6);
    CHECK(s.bulk.bytes == 7500);
    CHECK(serq_next(&s, NULL) == P(1));
    serq_clear(&s, drop);

    /* bigger than a queue: dropped at once */
    nfreed = 0;
    serq_put(&s, P(9), 4000, true, drop);
    CHECK(nfreed == 1 && freed[0] == 9 && serq_empty(&s));

    /* no-queue build: whole packets only */
    CHECK(serq_admit(8192, 1500));
    CHECK(!serq_admit(0, 40));
    CHECK(!serq_admit(LINK_MAX_WIRE, 40));
    uint32_t room = 1500 + 1500 / 8 + 16 + LINK_MAX_WIRE - 1;
    CHECK(!serq_admit(room, 1500) && serq_admit(room, 100));

    {   static const float rate[] = { 57600, 111607, 260417, 520833, 1562500 };
        for (int i = 0; i < 5; i++) for (int e = -1; e <= 1; e++) {
            float busy, m = stream(rate[i], rate[i] * (1.0f + (float)e / 100.0f), true, &busy);
            CHECK(m < 4096.0f);                                         /* never refused by the cable, so never a stopped link */
            CHECK(busy > (i < 4 ? 0.90f : 0.55f));                       /* and the line stays busy (at 1562500 the Internet is slower) */
            CHECK(i > 2 || m < rate[i] / 10.0f * 0.06f + 256.0f);       /* a game's update waits little behind it */
        }
        float busy; CHECK(stream(111607, 111607, false, &busy) > 4096.0f);   /* without it the cable's buffer runs over */
        CHECK(stream(57600, 0, true, &busy) < 4096.0f);                      /* the rate not known yet: taken as slow */
    }

    printf("%s: %d failures\n", bad ? "FAIL" : "ok", bad);
    return bad != 0;
}
