/* leds_model.h: colours per connection (the Dreamcast menu's caption colours), service, data blinks */
#include <stdio.h>
#include <assert.h>
#include "leds_model.h"

static int checks;
#define CHECK(x) do { assert(x); checks++; } while (0)

int main(void) {
    /* the wire order */
    CHECK(led_grb(LED_RGB(1, 2, 3)) == 0x020103u);
    CHECK(led_grb(LED_RED) == 0x001000u && led_grb(LED_GREEN) == 0x100000u && led_grb(LED_BLUE) == 0x000010u);
    /* every colour distinct, none off, none brighter than LED_I */
    uint32_t c[] = { LED_ORANGE, LED_GREEN, LED_BLUE, LED_MAGENTA, LED_CYAN, LED_WHITE, LED_SKY, LED_RED };
    for (int i = 0; i < 8; i++) {
        CHECK(c[i] != LED_OFF);
        for (int j = 0; j < i; j++) CHECK(c[i] != c[j]);
        CHECK((c[i] >> 16 & 255) <= LED_I && (c[i] >> 8 & 255) <= LED_I && (c[i] & 255) <= LED_I);
    }

    /* data blinks: dark 40 ms, then lit for at least 120 ms however much data comes */
    led_act_t a = { 0 };
    CHECK(!led_act_dark(&a, 5, 1000));
    CHECK(!led_act_dark(&a, 5, 1010));
    CHECK(led_act_dark(&a, 6, 1020));
    CHECK(led_act_dark(&a, 7, 1050));
    CHECK(!led_act_dark(&a, 8, 1060));
    CHECK(!led_act_dark(&a, 9, 1100) && !led_act_dark(&a, 10, 1179));
    CHECK(led_act_dark(&a, 11, 1180));
    int dark = 0, edges = 0; bool was = true;
    for (uint32_t t = 2000; t < 3000; t++) { bool d = led_act_dark(&a, t, t); dark += d; edges += d && !was; was = d; }
    CHECK(edges >= 5 && edges <= 7 && dark < 300);
    for (uint32_t t = 3000; t < 3500; t++) CHECK(!led_act_dark(&a, 4000, t) || t < 3040);
    led_act_t w = { 0 }; led_act_dark(&w, 0, 0xFFFFFFF0u);
    CHECK(led_act_dark(&w, 1, 0xFFFFFFF8u) && led_act_dark(&w, 1, 10) && !led_act_dark(&w, 1, 40));

    /* the cable */
    CHECK(led_cable(false, false, 2, false, false, 50) == LED_RED && led_cable(false, false, 2, false, false, 500) == LED_OFF);
    CHECK(led_cable(false, true, 0, false, false, 50) == LED_RED && led_cable(false, true, 0, false, false, 150) == LED_OFF &&
          led_cable(false, true, 0, false, false, 250) == LED_RED);                    /* damaged: double flash */
    CHECK(led_cable(false, false, 0, false, false, 250) == LED_OFF);                   /* plain: single */
    CHECK(led_cable(true, false, 2, false, false, 500) == LED_WHITE);
    CHECK(led_cable(true, false, 2, false, true, 500) == LED_WHITE);
    CHECK(led_cable(true, false, 0, false, false, 500) == LED_ORANGE);
    CHECK(led_cable(true, false, 1, false, false, 500) == LED_BLUE);
    CHECK(led_cable(true, false, 1, true, false, 500) == LED_CYAN);
    CHECK(led_cable(true, false, 1, true, true, 500) == LED_OFF);

    /* the box: idle shows the chosen service */
    CHECK(led_box(true, true, LED_WAY_NONE, false, false, false, 500) == LED_DCNOW);
    CHECK(led_box(true, true, LED_WAY_NONE, false, true, false, 500) == LED_DCNET);
    CHECK(led_box(true, false, LED_WAY_NONE, false, true, false, 50) == LED_DCNET && led_box(true, false, LED_WAY_NONE, false, true, false, 500) == LED_OFF);
    CHECK(led_box(false, true, LED_WAY_NONE, false, false, false, 50) == LED_RED && led_box(false, true, LED_WAY_NONE, false, false, false, 500) == LED_OFF);
    /* online: the way's colour, a service flash every 3 s */
    CHECK(led_box(true, true, LED_WAY_SERIAL, false, false, false, 500) == LED_ORANGE);
    CHECK(led_box(true, true, LED_WAY_MODEM, false, false, false, 500) == LED_GREEN);
    CHECK(led_box(true, true, LED_WAY_W5500, false, false, false, 500) == LED_BLUE);
    CHECK(led_box(true, false, LED_WAY_BBA, false, false, false, 500) == LED_MAGENTA);
    CHECK(led_box(true, true, LED_WAY_MODEM, false, true, false, 3050) == LED_DCNET);
    CHECK(led_box(true, true, LED_WAY_MODEM, false, false, false, 6100) == LED_DCNOW);
    CHECK(led_box(true, true, LED_WAY_MODEM, false, true, false, 3200) == LED_GREEN);
    CHECK(led_box(true, true, LED_WAY_BBA, false, false, true, 500) == LED_OFF);       /* data blink */
    /* setting up: fast blink; no Internet: alternate with red */
    CHECK(led_box(true, true, LED_WAY_MODEM, true, false, false, 100) == LED_GREEN && led_box(true, true, LED_WAY_MODEM, true, false, false, 200) == LED_OFF);
    CHECK(led_box(false, true, LED_WAY_SERIAL, false, false, false, 100) == LED_ORANGE && led_box(false, true, LED_WAY_SERIAL, false, false, false, 700) == LED_RED);
    printf("%d checks ok\n", checks);
    return 0;
}
