/* leds_model.h: colours per connection, data blinks */
#include <stdio.h>
#include <assert.h>
#include "leds_model.h"

static int checks;
#define CHECK(x) do { assert(x); checks++; } while (0)

int main(void) {
    /* the wire order */
    CHECK(led_grb(LED_RGB(1, 2, 3)) == 0x020103u);
    CHECK(led_grb(LED_RED) == 0x001000u && led_grb(LED_GREEN) == 0x100000u && led_grb(LED_BLUE) == 0x000010u);
    /* every connection its own colour, none of them off or red */
    uint32_t c[] = { LED_BLUE, LED_CYAN, LED_MAGENTA, LED_YELLOW, LED_WHITE, LED_GREEN, LED_RED, LED_ORANGE };
    for (int i = 0; i < 8; i++) { CHECK(c[i] != LED_OFF); for (int j = 0; j < i; j++) CHECK(c[i] != c[j]); }
    /* no channel brighter than LED_I */
    for (int i = 0; i < 8; i++) CHECK((c[i] >> 16 & 255) <= LED_I && (c[i] >> 8 & 255) <= LED_I && (c[i] & 255) <= LED_I);

    /* data blinks: dark 40 ms, then lit for at least 120 ms however much data comes */
    led_act_t a = { 0 };
    CHECK(!led_act_dark(&a, 5, 1000));                         /* the first look only takes the count */
    CHECK(!led_act_dark(&a, 5, 1010));
    CHECK(led_act_dark(&a, 6, 1020));                          /* data: dark */
    CHECK(led_act_dark(&a, 7, 1050));                          /* still within 40 ms */
    CHECK(!led_act_dark(&a, 8, 1060));                         /* lit again, though data keeps coming */
    CHECK(!led_act_dark(&a, 9, 1100) && !led_act_dark(&a, 10, 1179));
    CHECK(led_act_dark(&a, 11, 1180));                         /* the gap is over: the next blink */
    int dark = 0, edges = 0; bool was = true;
    for (uint32_t t = 2000; t < 3000; t++) { bool d = led_act_dark(&a, t, t); dark += d; edges += d && !was; was = d; }
    CHECK(edges >= 5 && edges <= 7 && dark < 300);             /* steady traffic: ~6 blinks a second, mostly lit */
    for (uint32_t t = 3000; t < 3500; t++) CHECK(!led_act_dark(&a, 4000, t) || t < 3040);   /* no data: no more blinks */
    led_act_t w = { 0 }; led_act_dark(&w, 0, 0xFFFFFFF0u);      /* the millisecond clock wraps */
    CHECK(led_act_dark(&w, 1, 0xFFFFFFF8u) && led_act_dark(&w, 1, 10) && !led_act_dark(&w, 1, 40));

    /* the cable */
    CHECK(led_cable(false, false, 2, false, false, 50) == LED_RED && led_cable(false, false, 2, false, false, 500) == LED_OFF);
    CHECK(led_cable(false, true, 0, false, false, 50) == LED_ORANGE);
    CHECK(led_cable(true, false, 2, false, false, 500) == LED_GREEN);
    CHECK(led_cable(true, false, 2, false, true, 500) == LED_GREEN);     /* Dreamcast off: no data blinks */
    CHECK(led_cable(true, false, 0, false, false, 500) == LED_BLUE);
    CHECK(led_cable(true, false, 1, false, false, 500) == LED_CYAN);
    CHECK(led_cable(true, false, 1, true, false, 500) == LED_MAGENTA);
    CHECK(led_cable(true, false, 1, true, true, 500) == LED_OFF);

    /* the box */
    CHECK(led_box(true, true, LED_WAY_NONE, false, false, 500) == LED_GREEN);
    CHECK(led_box(true, false, LED_WAY_NONE, false, false, 50) == LED_GREEN && led_box(true, false, LED_WAY_NONE, false, false, 500) == LED_OFF);
    CHECK(led_box(false, true, LED_WAY_NONE, false, false, 50) == LED_RED && led_box(false, true, LED_WAY_NONE, false, false, 500) == LED_OFF);
    CHECK(led_box(true, true, LED_WAY_SERIAL, false, false, 500) == LED_BLUE);
    CHECK(led_box(true, true, LED_WAY_MODEM, false, false, 500) == LED_YELLOW);
    CHECK(led_box(true, true, LED_WAY_W5500, false, false, 500) == LED_CYAN);
    CHECK(led_box(true, false, LED_WAY_BBA, false, false, 500) == LED_WHITE);     /* the BBA socket needs no cable link */
    CHECK(led_box(true, true, LED_WAY_BBA, false, true, 500) == LED_OFF);
    CHECK(led_box(true, true, LED_WAY_MODEM, true, false, 100) == LED_YELLOW && led_box(true, true, LED_WAY_MODEM, true, false, 200) == LED_OFF);
    CHECK(led_box(false, true, LED_WAY_SERIAL, false, false, 100) == LED_BLUE && led_box(false, true, LED_WAY_SERIAL, false, false, 700) == LED_RED);
    printf("%d checks ok\n", checks);
    return 0;
}
