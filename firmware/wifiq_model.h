/*
 * The box's own way to the Internet, watched (owner, 2026-12-12: Alien Front Online showed a
 * network message the moment the box's DCNow! report also failed; nothing in the log said why).
 * Each target (the router, and a server on the Internet) is pinged every 2 s; the Wi-Fi signal is
 * read with it. Lines (wifi.c says them):
 *   - at once when a target has missed 2 pings in a row ("... has not answered for 4 s"), and when
 *     it answers again ("... answers again after 7 s without");
 *   - every 60 s during a Dreamcast session: signal now and weakest, answers, average and slowest;
 *   - outside a session only when something was off in that minute (a loss, an answer over
 *     300 ms, a signal under -78 dBm).
 * Host-testable: tests/test_wifiq.c. Needs <stdint.h>, <stdbool.h>, <stdio.h>.
 */
#pragma once

#define WQ_WINDOW_MS   60000u
#define WQ_OUT_MISSES  2u
#define WQ_SLOW_MS     300u
#define WQ_WEAK_DBM    (-78)

typedef struct {
    const char *name;                  /* "the router", "the Internet (1.1.1.1)" */
    uint32_t win_start;
    uint32_t sent, lost, rtt_sum, rtt_max;
    int rssi_now, rssi_min; bool have_rssi;
    uint32_t misses;                   /* in a row */
    bool out; uint32_t out_since;
    uint32_t outages;                  /* all of them, for the page */
} wq_t;

static inline void wq_init(wq_t *q, const char *name, uint32_t now) {
    *q = (wq_t){ 0 };
    q->name = name; q->win_start = now;
}

static inline void wq_rssi(wq_t *q, int dbm) {
    q->rssi_now = dbm;
    if (!q->have_rssi || dbm < q->rssi_min) q->rssi_min = dbm;
    q->have_rssi = true;
}

/* one ping's result; returns the length of a line to say now (0: none) */
static inline int wq_ping(wq_t *q, bool answered, uint32_t rtt_ms, uint32_t now, char *out, size_t cap) {
    q->sent++;
    if (!answered) {
        q->lost++;
        if (++q->misses == 1) q->out_since = now;
        if (q->misses == WQ_OUT_MISSES && !q->out) {
            q->out = true; q->outages++;
            return snprintf(out, cap, "Wi-Fi: %s has not answered for %lu s (signal %d dBm)", q->name,
                            (unsigned long)((now - q->out_since) / 1000 + 2), q->rssi_now);
        }
        return 0;
    }
    q->rtt_sum += rtt_ms;
    if (rtt_ms > q->rtt_max) q->rtt_max = rtt_ms;
    bool was_out = q->out;
    uint32_t since = q->out_since;
    q->misses = 0; q->out = false;
    if (was_out)
        return snprintf(out, cap, "Wi-Fi: %s answers again after %lu s without (signal %d dBm)", q->name,
                        (unsigned long)((now - since) / 1000), q->rssi_now);
    return 0;
}

/* once a second or so: the minute's summary when it is due; returns the line's length (0: none) */
static inline int wq_tick(wq_t *q, uint32_t now, bool dc_session, char *out, size_t cap) {
    if (now - q->win_start < WQ_WINDOW_MS) return 0;
    uint32_t ok = q->sent - q->lost;
    bool off = q->lost || q->rtt_max > WQ_SLOW_MS || (q->have_rssi && q->rssi_min < WQ_WEAK_DBM);
    int k = 0;
    if (q->sent && (dc_session || off))
        k = snprintf(out, cap, "Wi-Fi, last minute: %s answered %lu of %lu, %lu ms on average, slowest %lu ms; signal %d dBm (weakest %d)%s",
                     q->name, (unsigned long)ok, (unsigned long)q->sent, (unsigned long)(ok ? q->rtt_sum / ok : 0),
                     (unsigned long)q->rtt_max, q->rssi_now, q->have_rssi ? q->rssi_min : q->rssi_now,
                     off ? "" : " (all fine)");
    q->win_start = now; q->sent = q->lost = q->rtt_sum = q->rtt_max = 0;
    q->rssi_min = q->rssi_now;
    return k;
}
