/* leds_model.h: one state drawn the same on both LEDs; colours per connection, patterns per status */
#include <stdio.h>
#include <assert.h>
#include "leds_model.h"

static int checks;
#define CHECK(x) do { assert(x); checks++; } while (0)
#define HI(h) led_level(h, LED_HI)

int main(void) {
    CHECK(led_grb(LED_RGB(1, 2, 3)) == 0x020103u);
    /* the four connections, distinct from each other, from white and from red */
    uint32_t c[] = { led_way_hue(LED_WAY_MODEM), led_way_hue(LED_WAY_SERIAL), led_way_hue(LED_WAY_W5500), led_way_hue(LED_WAY_BBA), LED_H_WHITE, LED_H_RED };
    for (int i = 0; i < 6; i++) for (int j = 0; j < i; j++) CHECK(c[i] != c[j]);
    CHECK(c[0] == LED_H_ORANGE && c[1] == LED_H_GREEN && c[2] == LED_H_BLUE && c[3] == LED_H_MAGENTA);
    CHECK(led_level(LED_H_ORANGE, LED_LO) != led_level(LED_H_RED, LED_LO));      /* dim orange keeps its green part */

    led_state_t s;
    /* start: the lamp test, in the colour order */
    s = led_box_state(0, false, true, true, LED_WAY_NONE, false, false);
    CHECK(s.phase == LEDP_START);
    CHECK(led_render(&s, 100, false, false) == HI(LED_H_ORANGE) && led_render(&s, 300, false, false) == HI(LED_H_GREEN) &&
          led_render(&s, 600, false, false) == HI(LED_H_BLUE) && led_render(&s, 800, false, false) == HI(LED_H_MAGENTA));
    /* idle: dim white breathing, never bright, never dark */
    s = led_box_state(5000, false, true, true, LED_WAY_NONE, false, false);
    CHECK(s.phase == LEDP_IDLE && s.fault == LEDF_NONE);
    uint32_t lo = 255, hi = 0;
    for (uint32_t t = 0; t < 4000; t += 10) {
        uint32_t v = led_render(&s, t, false, false) & 255;
        CHECK(v && v <= LED_LO * 2);
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    CHECK(hi > lo + 4);                                                            /* it breathes */
    CHECK(led_render(&s, 1950, false, false) != HI(LED_H_WHITE));                   /* no ticks with DCNow! */
    /* idle, DCNet chosen: two bright white ticks at the top of each breath */
    s = led_box_state(5000, false, true, true, LED_WAY_NONE, false, true);
    CHECK(led_render(&s, 1920, false, false) == HI(LED_H_WHITE) && led_render(&s, 2000, false, false) != HI(LED_H_WHITE) &&
          led_render(&s, 2070, false, false) == HI(LED_H_WHITE) && led_render(&s, 2200, false, false) != HI(LED_H_WHITE));
    /* connecting: slow blink in the way's colour */
    s = led_box_state(5000, false, true, true, LED_WAY_MODEM, true, false);
    CHECK(s.phase == LEDP_CONNECTING);
    CHECK(led_render(&s, 100, false, false) == HI(LED_H_ORANGE) && led_render(&s, 600, false, false) == LED_OFF);
    /* online: bright steady, data dips to dim, DCNet ticks every 3 s */
    s = led_box_state(5000, false, true, true, LED_WAY_SERIAL, false, false);
    CHECK(s.phase == LEDP_ONLINE && led_render(&s, 1000, false, false) == HI(LED_H_GREEN));
    CHECK(led_render(&s, 1000, true, false) == led_level(LED_H_GREEN, LED_LO));
    CHECK(led_render(&s, 3020, false, false) == HI(LED_H_GREEN));                    /* DCNow!: no ticks */
    s.dcnet = 1;
    CHECK(led_render(&s, 3020, false, false) == HI(LED_H_WHITE) && led_render(&s, 3100, false, false) == HI(LED_H_GREEN) &&
          led_render(&s, 3170, false, false) == HI(LED_H_WHITE));
    s = led_box_state(5000, false, true, true, LED_WAY_W5500, false, false);
    CHECK(led_render(&s, 500, false, false) == HI(LED_H_BLUE));
    s = led_box_state(5000, false, true, true, LED_WAY_BBA, false, false);
    CHECK(led_render(&s, 500, false, false) == HI(LED_H_MAGENTA));
    /* SD: white flickers on top */
    CHECK(led_render(&s, 500, false, true) == HI(LED_H_WHITE));
    /* update: white slow blink, nothing else */
    s = led_box_state(5000, true, false, false, LED_WAY_BBA, false, false);
    CHECK(s.phase == LEDP_UPDATE && led_render(&s, 100, false, true) == HI(LED_H_WHITE) && led_render(&s, 600, false, false) == LED_OFF);

    /* faults: n red flashes then a 2 s pause; online keeps its colour in the pause, idle stays dark */
    s = led_box_state(5000, false, false, true, LED_WAY_NONE, false, false);
    CHECK(s.fault == LEDF_NO_INET);
    int reds = 0; bool was = false;
    for (uint32_t t = 0; t < 2400; t++) { bool r = led_render(&s, t, false, false) == HI(LED_H_RED); reds += r && !was; was = r; }
    CHECK(reds == 1 && led_render(&s, 1500, false, false) == LED_OFF);
    s = led_box_state(5000, false, true, false, LED_WAY_NONE, false, false);
    CHECK(s.fault == LEDF_NO_LINK);
    reds = 0; was = false;
    for (uint32_t t = 0; t < 2800; t++) { bool r = led_render(&s, t, false, false) == HI(LED_H_RED); reds += r && !was; was = r; }
    CHECK(reds == 2);
    s = led_box_state(5000, false, false, true, LED_WAY_MODEM, false, false);
    CHECK(led_render(&s, 100, false, false) == HI(LED_H_RED) && led_render(&s, 1500, false, false) == HI(LED_H_ORANGE));
    s = led_box_state(5000, false, false, true, LED_WAY_MODEM, true, false);         /* connecting with a fault: steady colour */
    CHECK(led_render(&s, 1500, false, false) == HI(LED_H_ORANGE) && led_render(&s, 1700, false, false) == HI(LED_H_ORANGE));

    /* the cable follows the box: the same colour at the same clock */
    led_state_t box = led_box_state(9000, false, true, true, LED_WAY_SERIAL, false, true), got; uint32_t clk = 0;
    uint8_t m[9]; size_t n = led_pack(m, &box, 123456789u);
    CHECK(n == 9 && led_unpack(m, n, &got, &clk) && clk == 123456789u);
    led_state_t cab = led_cable_state(true, &got, 9000, true, false);
    for (uint32_t t = 0; t < 10000; t += 7) CHECK(led_render(&cab, t, false, false) == led_render(&box, t, false, false));
    /* ... its own view when the box's state is stale or the link is down */
    cab = led_cable_state(false, &got, 9000, true, false);
    CHECK(cab.fault == LEDF_NO_LINK);
    cab = led_cable_state(true, &got, 9000, false, true);
    CHECK(cab.fault == LEDF_LINK_BAD);
    reds = 0; was = false;
    for (uint32_t t = 0; t < 3200; t++) { bool r = led_render(&cab, t, false, false) == HI(LED_H_RED); reds += r && !was; was = r; }
    CHECK(reds == 3);
    cab = led_cable_state(true, &got, 100, true, false);
    CHECK(cab.phase == LEDP_START);
    /* the box's own no-link state matches the cable's */
    led_state_t bl = led_box_state(9000, false, true, false, LED_WAY_NONE, false, false), cl = led_cable_state(false, &got, 9000, false, false);
    for (uint32_t t = 0; t < 5000; t += 11) CHECK(led_render(&bl, t, false, false) == led_render(&cl, t, false, false));
    /* bad messages */
    m[1] = 9; CHECK(!led_unpack(m, 9, &got, &clk));
    CHECK(!led_unpack(m, 8, &got, &clk));
    uint8_t q[5]; uint32_t cnt = 0;
    CHECK(led_pack_sd(q, 77) == 5 && led_unpack_sd(q, 5, &cnt) && cnt == 77 && !led_unpack_sd(m, 9, &cnt));

    /* data dips: at most ~6 a second */
    led_act_t a = { 0 };
    int dips = 0; was = false;
    for (uint32_t t = 0; t < 1000; t++) { bool d = led_act_dark(&a, t, t); dips += d && !was; was = d; }
    CHECK(dips >= 5 && dips <= 7);
    /* after 30 days of no traffic (constant USB power) a burst still dips at once, and the dip ends */
    { uint32_t t0 = 999u + 30u * 86400000u; bool d0 = led_act_dark(&a, 5000, t0);
      CHECK(d0 && !led_act_dark(&a, 5000, t0 + 500)); }
    printf("%d checks ok\n", checks);
    return 0;
}
