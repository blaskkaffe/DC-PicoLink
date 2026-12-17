/*
 * dccheck's line tests (UDP port 32771), only for the Dreamcast's own addresses (no test traffic
 * for anyone on the home network):
 *
 *   "DCBURST <count> <size>"  count numbered datagrams with a known pattern, paced below what the
 *        way to the Dreamcast takes (serial and modem: one per its time on the wire; the W5500 cable
 *        and the BBA: 50 KB/s). dccheck checks every byte: the link's integrity, without KallistiOS's
 *        TCP in the result (no official game uses it).
 *   "DCSPEED <size> <step ms>"  the speed down to the Dreamcast: steps of rising rates, each for
 *        step ms; then "DCSE" datagrams with what was sent per step. dccheck counts what arrived
 *        per step: the fastest step without loss is the way's speed (2026-12-13).
 *   "DCUP" datagrams from the Dreamcast, then "DCUPEND <sent>": the speed up from it; answered
 *        with "DCUPRES <received> <bytes> <ms>", then " step:received:bytes:ms" for each step of a
 *        stepped test (dccheck 0.5.0.10 on: byte 9 'S', byte 10 the step, the Dreamcast paces each
 *        step; KallistiOS's sendto takes more than the way carries and drops the rest unseen).
 *
 * Pacing runs on the microsecond clock: FreeRTOS's 10 ms tick made the "every 2 ms" of the W5500
 * line test really one per tick (0.5.0.7: 44 of 48 arrived).
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "app.h"

#define BURST_PORT 32771
#define BURST_MAX_N 128
#define BURST_MAX_SZ 1400
#define SPEED_MAX_STEPS 12

static bool from_dc(uint32_t a) {                     /* network order */
    return a && (a == ppp_dc_ip() || a == dc_eth_dc_ip() || a == wired_dc_ip());
}

/* the way the Dreamcast is on, and its line rate in bytes a second (0: Ethernet, no line rate) */
static const char *way(uint32_t a, uint32_t *line_bps) {
    *line_bps = 0;
    if (a == ppp_dc_ip()) {
        bool su;
        if (ppp_led_way(&su) == 2) { *line_bps = 33600 / 10; return "modem"; }
        uint32_t b = link_wire_baud();               /* the rate the Dreamcast really runs (the cable follows it) */
        if (!b) b = link_port_baud();
        *line_bps = b / 10;
        return "serial";
    }
    return a == dc_eth_dc_ip() ? "W5500 cable" : "BBA";
}

/* send at the schedule: wait while more than one tick ahead, then send (bursts of at most one
   tick's worth: the average rate is exact, the 10 ms tick no longer sets it) */
static void wait_until(int64_t t_us) {
    while (t_us - esp_timer_get_time() > 10000) vTaskDelay(1);
}

static int fill(uint8_t *b, unsigned sz, unsigned i, unsigned hdr) {
    for (unsigned j = hdr; j < sz; j++) b[j] = (uint8_t)(i * 7 + j * 13 + (j >> 8));
    return (int)sz;
}

/* packets to the Dreamcast that the box itself dropped on this way: the W5500 cable's link full, or the
   serial queue full. Where the loss was, here or after the box, is the first thing a lossy run needs
   (serial at 1562500 lost 12 of 48, 2026-12-17: box or Dreamcast?). */
static uint32_t box_drops(const char *w) { return w[0] == 'W' ? dc_eth_tx_drops() : w[0] == 'B' ? 0 : ppp_queue_drops(); }
static void line_test(int s, uint8_t *b, unsigned n, unsigned sz, const struct sockaddr_in *to, socklen_t tl) {
    uint32_t line;
    const char *w = way(to->sin_addr.s_addr, &line);
    /* serial/modem: one per its time on the wire (+ PPP/IP/UDP headers and escapes); Ethernet: 50 KB/s */
    uint64_t gap_us = line ? (uint64_t)(sz + 60) * 1100000ull / line + 1000 : (uint64_t)sz * 1000000ull / 51200;
    say_line("line test (%s): %u datagrams of %u bytes to the Dreamcast, one every %.1f ms", w, n, sz, (double)gap_us / 1000);
    int64_t t = esp_timer_get_time();
    unsigned failed = 0;
    uint32_t drop0 = box_drops(w);
    for (unsigned i = 0; i < n; i++) {
        wait_until(t);
        b[0] = (uint8_t)(i >> 8); b[1] = (uint8_t)i; b[2] = (uint8_t)(n >> 8); b[3] = (uint8_t)n;
        fill(b, sz, i, 4);
        if (sendto(s, b, sz, 0, (const struct sockaddr *)to, tl) < 0) failed++;
        t += (int64_t)gap_us;
    }
    if (failed) say_line("line test: %u of %u datagrams could not be sent here (no room in the box)", failed, n);
    vTaskDelay(pdMS_TO_TICKS(200));
    uint32_t dropped = box_drops(w) - drop0;
    if (w[0] == 'W') { if (dropped) say_line("line test: %lu frames to the W5500 cable dropped in the box (its link to the cable was full)", (unsigned long)dropped); }
    else if (line) say_line("line test (%s): %lu of %u dropped in the box (its queue to the line full)%s", w, (unsigned long)dropped, n,
                            dropped ? "" : ": any missing ones were lost after the box");
}

static void speed_down(int s, uint8_t *b, unsigned sz, unsigned step_ms, const struct sockaddr_in *to, socklen_t tl) {
    uint32_t line;
    const char *w = way(to->sin_addr.s_addr, &line);
    uint32_t kbs[SPEED_MAX_STEPS]; unsigned ns = 0;
    if (line) {                                   /* around the line rate: below it, at it, past it */
        static const uint16_t pc[] = { 50, 75, 90, 100, 110, 125 };
        uint32_t r = line * 94 / 100;             /* payload share of PPP/IP/UDP on the wire */
        for (unsigned i = 0; i < sizeof pc / sizeof pc[0]; i++) kbs[ns++] = r * pc[i] / 100;   /* bytes a second here */
    } else {
        /* the W5500 cable: past what KallistiOS's bit-banged serial port can clock (~600-800 KB/s);
           the BBA (100 Mbit): past what the box's wired side passes */
        static const uint16_t kw[] = { 25, 50, 100, 150, 200, 300, 400, 600, 800, 1200 };
        static const uint16_t kb[] = { 50, 100, 200, 400, 600, 800, 1200, 1600, 2400, 3200, 4800 };
        bool bba = w[0] == 'B';
        const uint16_t *k = bba ? kb : kw;
        unsigned nk = bba ? sizeof kb / sizeof kb[0] : sizeof kw / sizeof kw[0];
        for (unsigned i = 0; i < nk; i++) kbs[ns++] = (uint32_t)k[i] * 1024;
    }
    static uint8_t sid;
    sid++;
    uint16_t sent[SPEED_MAX_STEPS] = { 0 };
    say_line("speed test (%s): %u steps of %u ms to the Dreamcast, %u to %u KB/s", w, ns, step_ms,
             (unsigned)(kbs[0] / 1024), (unsigned)(kbs[ns - 1] / 1024));
    uint32_t sdrop[SPEED_MAX_STEPS] = { 0 };
    for (unsigned st = 0; st < ns; st++) {
        uint32_t d0 = box_drops(w);
        uint64_t gap_us = (uint64_t)sz * 1000000ull / kbs[st];
        unsigned cnt = (unsigned)((uint64_t)kbs[st] * step_ms / 1000 / sz);
        if (cnt < 4) cnt = 4;
        int64_t t = esp_timer_get_time();
        for (unsigned i = 0; i < cnt && i < 65535; i++) {
            wait_until(t);
            memcpy(b, "DCSD", 4); b[4] = (uint8_t)st; b[5] = (uint8_t)ns; b[6] = (uint8_t)(i >> 8); b[7] = (uint8_t)i;
            b[8] = (uint8_t)((kbs[st] / 1024) >> 8); b[9] = (uint8_t)(kbs[st] / 1024); b[10] = sid; b[11] = 0;
            fill(b, sz, i, 12);
            sendto(s, b, sz, 0, (const struct sockaddr *)to, tl);   /* a refused send counts as lost: the way took no more */
            sent[st]++;
            t += (int64_t)gap_us;
        }
        vTaskDelay(pdMS_TO_TICKS(line ? 400 : 100));   /* the queues empty between the steps */
        sdrop[st] = box_drops(w) - d0;
    }
    if (w[0] != 'B') {                            /* where the losses were: here, or after the box */
        char dl[96]; int dn = 0; uint32_t tot = 0;
        for (unsigned st = 0; st < ns; st++) { tot += sdrop[st]; dn += snprintf(dl + dn, sizeof dl - (size_t)dn, "%s%lu", st ? " " : "", (unsigned long)sdrop[st]); }
        if (w[0] == 'W') { if (tot) say_line("speed test (W5500 cable): dropped in the box per step (its link to the cable full): %s", dl); }
        else say_line("speed test (%s): dropped in the box per step (its queue to the line full): %s", w, dl);
    }
    vTaskDelay(pdMS_TO_TICKS(line ? 1500 : 300));
    for (int k = 0; k < 3; k++) {                 /* what was sent per step, 3 times (one may be lost) */
        memcpy(b, "DCSE", 4); b[4] = sid; b[5] = (uint8_t)ns;
        for (unsigned st = 0; st < ns; st++) {
            uint32_t kb = kbs[st] / 1024 ? kbs[st] / 1024 : 1;
            b[6 + st * 4] = (uint8_t)(kb >> 8); b[7 + st * 4] = (uint8_t)kb;
            b[8 + st * 4] = (uint8_t)(sent[st] >> 8); b[9 + st * 4] = (uint8_t)sent[st];
        }
        sendto(s, b, 6 + ns * 4, 0, (const struct sockaddr *)to, tl);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

static void task(void *arg) {
    (void)arg;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) { say_line("line test: no socket"); task_ext_end(); return; }
    struct sockaddr_in me = { .sin_family = AF_INET, .sin_port = htons(BURST_PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(s, (struct sockaddr *)&me, sizeof me) < 0) { say_line("line test: port %d busy", BURST_PORT); close(s); task_ext_end(); return; }
    static uint8_t b[BURST_MAX_SZ + 1];
    struct { uint8_t sid; uint32_t n, bytes; int64_t t0, t1; } up = { 0 };
    static struct { uint32_t n, bytes; int64_t t0, t1; } ups[SPEED_MAX_STEPS];
    for (;;) {
        struct sockaddr_in from; socklen_t fl = sizeof from;
        int k = recvfrom(s, b, sizeof b - 1, 0, (struct sockaddr *)&from, &fl);
        if (k <= 0) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        if (!from_dc(from.sin_addr.s_addr)) continue;
        if (k >= 9 && !memcmp(b, "DCUP", 4) && b[4] != 'E') {          /* the speed up: count, nothing else */
            int64_t t = esp_timer_get_time();
            if (b[4] != up.sid || !up.n || t - up.t1 > 3000000) {   /* a new test (a restarted dccheck counts sids from 1 again) */ up.sid = b[4]; up.n = 0; up.bytes = 0; up.t0 = t; memset(ups, 0, sizeof ups); }
            up.n++; up.bytes += (uint32_t)k; up.t1 = t;
            if (k >= 11 && b[9] == 'S' && b[10] < SPEED_MAX_STEPS) {
                unsigned st = b[10];
                if (!ups[st].n) ups[st].t0 = t;
                ups[st].n++; ups[st].bytes += (uint32_t)k; ups[st].t1 = t;
            }
            continue;
        }
        b[k] = 0;
        unsigned n = 0, sz = 0, ms = 0;
        if (sscanf((const char *)b, "DCUPEND %u", &n) == 1) {
            char a[64 + SPEED_MAX_STEPS * 40];
            uint32_t span = up.t1 > up.t0 ? (uint32_t)((up.t1 - up.t0) / 1000) : 0;
            int an = snprintf(a, sizeof a, "DCUPRES %lu %lu %lu", (unsigned long)up.n, (unsigned long)up.bytes, (unsigned long)span);
            for (unsigned st = 0; st < SPEED_MAX_STEPS; st++)
                if (ups[st].n)
                    an += snprintf(a + an, sizeof a - (size_t)an, " %u:%lu:%lu:%lu", st, (unsigned long)ups[st].n,
                                   (unsigned long)ups[st].bytes, (unsigned long)((ups[st].t1 - ups[st].t0) / 1000));
            sendto(s, a, (size_t)an, 0, (struct sockaddr *)&from, fl);
            /* the answer may be lost (1562500 baud, 2026-12-13): dccheck asks again with the same
               count and gets the same answer; the counts stay until its next test starts (another
               sid). Clearing them here answered the second ask with "0 of 2905". */
            uint32_t ln; const char *w = way(from.sin_addr.s_addr, &ln);
            static uint8_t told_sid; static unsigned told_n;
            if (n && (up.sid != told_sid || n != told_n))
                say_line("speed test (%s): %lu of %u datagrams from the Dreamcast arrived, %lu KB/s", w, (unsigned long)up.n, n,
                         (unsigned long)(span ? up.bytes / span : 0));
            told_sid = up.sid; told_n = n;
        } else if (sscanf((const char *)b, "DCSPEED %u %u", &sz, &ms) == 2) {
            if (sz < 64) sz = 64;
            if (sz > BURST_MAX_SZ) sz = BURST_MAX_SZ;
            if (ms < 200) ms = 200;
            if (ms > 4000) ms = 4000;
            speed_down(s, b, sz, ms, &from, fl);
        } else if (sscanf((const char *)b, "DCBURST %u %u", &n, &sz) == 2) {
            if (n < 1) n = 1;
            if (n > BURST_MAX_N) n = BURST_MAX_N;
            if (sz < 16) sz = 16;
            if (sz > BURST_MAX_SZ) sz = BURST_MAX_SZ;
            line_test(s, b, n, sz, &from, fl);
        }
    }
}

void burst_start(void) {                             /* stack in PSRAM: it never touches the flash, UDP only */
    task_ext(task, "linetest", 8192, NULL, 4, NULL);   /* 4096 overflowed in the W5500 speed step (step lists, answers, say_line), 2026-12-15 */
}
