/* callend_model.h: a serial call ends like a modem call when the Dreamcast is gone. */
#include <stdio.h>
#include "callend_model.h"

static int bad;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); bad++; } } while (0)

/* run one rule for `ms` in 1-second hello steps; returns when it fired (ms) or -1 */
static int run(ce_t *c, bool call, int mode, bool here, bool up, uint32_t from, uint32_t ms) {
    for (uint32_t t = from; t <= from + ms; t += 1000) if (ce_step(c, call, mode, here, up, t)) return (int)(t - from);
    return -1;
}

int main(void) {
    ce_t c = { 0 };
    CHECK(run(&c, true, CE_MODE_SERIAL, true, true, 0, 600000) < 0, "a call in serial mode, routed here: never ends (10 min)");
    CHECK(run(&c, true, CE_MODE_UNKNOWN, true, true, 0, 600000) < 0, "an old cable without link.mode: never ends");
    c = (ce_t){ 0 };
    int t = run(&c, true, CE_MODE_OFFLINE, true, true, 1000, 10000);
    CHECK(t >= 2000 && t <= 3000, "Dreamcast off: the call ends after 2 s");
    c = (ce_t){ 0 };
    t = run(&c, true, CE_MODE_SPI, true, true, 0, 10000);
    CHECK(t >= 2000 && t <= 3000, "a W5500 game after a reset: the call ends after 2 s");
    c = (ce_t){ 0 };
    t = run(&c, true, CE_MODE_SERIAL, false, true, 0, 10000);
    CHECK(t >= 2000 && t <= 3000, "a computer took the serial port: ends");
    c = (ce_t){ 0 };
    t = run(&c, true, CE_MODE_SERIAL, true, false, 0, 20000);
    CHECK(t >= 5000 && t <= 6000, "no cable for 5 s: ends");
    /* one stray report does not end a call */
    c = (ce_t){ 0 };
    CHECK(!ce_step(&c, true, CE_MODE_OFFLINE, true, true, 0), "first offline report: not yet");
    CHECK(!ce_step(&c, true, CE_MODE_SERIAL, true, true, 1000), "back to serial");
    CHECK(!ce_step(&c, true, CE_MODE_OFFLINE, true, true, 2000), "offline again: the timer starts over");
    CHECK(!ce_step(&c, true, CE_MODE_OFFLINE, true, true, 3000), "1 s later: not yet");
    CHECK(ce_step(&c, true, CE_MODE_OFFLINE, true, true, 4000) == CE_WHY_OFF, "2 s in a row: ends, reason off");
    /* no call: nothing, and no stale timer for the next call */
    c = (ce_t){ 0 };
    CHECK(run(&c, false, CE_MODE_OFFLINE, true, true, 0, 10000) < 0, "no call: nothing to end");
    CHECK(!ce_step(&c, true, CE_MODE_OFFLINE, true, true, 11000), "a new call starts its own 2 s");
    /* a change of reason starts the wait again */
    c = (ce_t){ 0 };
    ce_step(&c, true, CE_MODE_OFFLINE, true, true, 0);
    CHECK(!ce_step(&c, true, CE_MODE_SPI, true, true, 1500), "off then spi: the wait starts over");
    CHECK(ce_step(&c, true, CE_MODE_SPI, true, true, 3500) == CE_WHY_SPI, "spi for 2 s: ends, reason spi");
    /* clock wrap */
    c = (ce_t){ 0 };
    ce_step(&c, true, CE_MODE_OFFLINE, true, true, 0xFFFFFC00u);
    CHECK(ce_step(&c, true, CE_MODE_OFFLINE, true, true, 0x00000800u) == CE_WHY_OFF, "the ms clock wraps");
    if (bad) { printf("callend: %d failures\n", bad); return 1; }
    printf("callend: all ok (off, SPI, USB took the port, no cable, stray reports, old cable)\n");
    return 0;
}
