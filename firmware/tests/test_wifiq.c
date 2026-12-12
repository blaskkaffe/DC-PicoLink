/* Host test: wifiq_model.h, the box's Wi-Fi and Internet watch. */
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "../wifiq_model.h"

static int fails;
#define CHECK(c, msg) do { if (!(c)) { printf("FAIL %s (line %d)\n", msg, __LINE__); fails++; } } while (0)

int main(void) {
    char o[256]; wq_t q; uint32_t t = 1000;
    wq_init(&q, "the router", t);
    /* all fine, no Dreamcast: nothing said, also not after a minute */
    int said = 0;
    for (int i = 0; i < 40; i++) { t += 2000; wq_rssi(&q, -60); said += wq_ping(&q, true, 3, t, o, sizeof o) > 0; said += wq_tick(&q, t, false, o, sizeof o) > 0; }
    CHECK(!said, "quiet when all is fine outside a session");
    /* the same during a session: one summary a minute, saying all is fine */
    said = 0;
    for (int i = 0; i < 30; i++) { t += 2000; wq_rssi(&q, -61); wq_ping(&q, true, 4, t, o, sizeof o); if (wq_tick(&q, t, true, o, sizeof o)) { said++; CHECK(strstr(o, "answered 30 of 30") && strstr(o, "all fine"), o); } }
    CHECK(said == 1, "one summary a minute in a session");
    /* one lost ping: no outage line, but the minute's summary comes even outside a session */
    t += 2000; CHECK(!wq_ping(&q, false, 0, t, o, sizeof o), "one miss is not an outage");
    said = 0;
    for (int i = 0; i < 30; i++) { t += 2000; wq_ping(&q, true, 4, t, o, sizeof o); if (wq_tick(&q, t, false, o, sizeof o)) { said++; CHECK(!strstr(o, "all fine"), o); } }
    CHECK(said == 1, "a loss is reported outside a session");
    /* an outage: said at the second miss, and when it ends, with its length */
    wq_rssi(&q, -74);
    t += 2000; CHECK(!wq_ping(&q, false, 0, t, o, sizeof o), "first miss quiet");
    t += 2000; CHECK(wq_ping(&q, false, 0, t, o, sizeof o) && strstr(o, "has not answered for 4 s") && strstr(o, "-74 dBm"), "outage said");
    for (int i = 0; i < 4; i++) { t += 2000; CHECK(!wq_ping(&q, false, 0, t, o, sizeof o), "said once per outage"); }
    t += 2000; CHECK(wq_ping(&q, true, 900, t, o, sizeof o) && strstr(o, "answers again after 12 s"), "end of the outage said");
    CHECK(q.outages == 1, "outage counted");
    /* weak signal alone is reported */
    wq_init(&q, "the router", t);
    said = 0;
    for (int i = 0; i < 30; i++) { t += 2000; wq_rssi(&q, i == 10 ? -82 : -70); wq_ping(&q, true, 5, t, o, sizeof o); if (wq_tick(&q, t, false, o, sizeof o)) { said++; CHECK(strstr(o, "weakest -82"), o); } }
    CHECK(said == 1, "a weak signal is reported");
    printf(fails ? "wifiq: %d failures\n" : "wifiq: all ok (quiet when fine, minute summaries in sessions, outages said at once and when over, losses, slow answers, weak signal)\n", fails);
    return fails != 0;
}
