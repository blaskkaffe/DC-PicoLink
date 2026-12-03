/*
 * The two RGB LEDs (WS2812: the RP2040-Zero's on GPIO16, the ESP32-S3 SuperMini's on GPIO48):
 * one colour per way the Dreamcast is connected, the same colour on both boards, and a short dark
 * blink whenever the Dreamcast's data passes.
 *
 *   colour      cable (RP2040)                         box (ESP32)
 *   blue        serial (PPP, dcload, a modem call)      a call over the serial cable
 *   cyan        W5500 (the cable's network)             the cable's network in use
 *   magenta     SD card being read or written           -
 *   yellow      -                                       a call through the USB modem
 *   white       -                                       the Dreamcast on the BBA socket
 *   green       link to the ESP32 up, Dreamcast off     ready: Internet and the cable link up
 *   red         no link to the ESP32 (flash once a s)   no Internet (flash once a second)
 *   orange      link damaged (flash once a second)      -
 * Box only: a call being set up blinks its colour fast; the Dreamcast connected without Internet
 * alternates its colour with red; the Internet without the cable link flashes green once a second.
 * Colours are 0xRRGGBB, dim (the LEDs sit next to the eye at full power); led_grb() for the wire.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define LED_I 0x10u                                   /* brightness of one channel */
#define LED_RGB(r, g, b) ((uint32_t)(r) << 16 | (uint32_t)(g) << 8 | (uint32_t)(b))
#define LED_OFF     0u
#define LED_RED     LED_RGB(LED_I, 0, 0)
#define LED_GREEN   LED_RGB(0, LED_I, 0)
#define LED_BLUE    LED_RGB(0, 0, LED_I)
#define LED_CYAN    LED_RGB(0, LED_I * 3 / 4, LED_I * 3 / 4)
#define LED_MAGENTA LED_RGB(LED_I * 3 / 4, 0, LED_I * 3 / 4)
#define LED_YELLOW  LED_RGB(LED_I * 3 / 4, LED_I * 3 / 4, 0)
#define LED_ORANGE  LED_RGB(LED_I, LED_I / 3, 0)
#define LED_WHITE   LED_RGB(LED_I * 2 / 3, LED_I * 2 / 3, LED_I * 2 / 3)

#define LED_ACT_DARK_MS 40u                           /* a data blink: this long dark */
#define LED_ACT_GAP_MS  120u                          /* then lit at least this long (steady traffic flickers ~6 times a second) */

static inline uint32_t led_grb(uint32_t rgb) { return (rgb >> 8 & 0xFFu) << 16 | (rgb >> 16 & 0xFFu) << 8 | (rgb & 0xFFu); }

/* data blinks: count = any counter that moves with the Dreamcast's data */
typedef struct { uint32_t seen, dark_until, next_ok; bool init; } led_act_t;
static inline bool led_act_dark(led_act_t *a, uint32_t count, uint32_t now_ms) {
    if (!a->init) { a->init = true; a->seen = count; a->next_ok = a->dark_until = now_ms; return false; }
    if (count != a->seen && (int32_t)(now_ms - a->next_ok) >= 0) {
        a->dark_until = now_ms + LED_ACT_DARK_MS;
        a->next_ok = now_ms + LED_ACT_DARK_MS + LED_ACT_GAP_MS;
    }
    a->seen = count;                                  /* data during the gap is shown by the next blink's wait, not queued */
    return (int32_t)(now_ms - a->dark_until) < 0;
}

static inline bool led__flash(uint32_t now_ms) { return now_ms % 1000u < 100u; }   /* 100 ms once a second */

/* the cable. mode: 0 serial, 1 SPI (W5500/SD), 2 Dreamcast off (dcmode.h) */
static inline uint32_t led_cable(bool link_up, bool link_damaged, int mode, bool sd_recent, bool act_dark, uint32_t now_ms) {
    if (!link_up) return led__flash(now_ms) ? (link_damaged ? LED_ORANGE : LED_RED) : LED_OFF;
    uint32_t c = mode == 0 ? LED_BLUE : mode == 1 ? (sd_recent ? LED_MAGENTA : LED_CYAN) : LED_GREEN;
    return mode != 2 && act_dark ? LED_OFF : c;
}

/* the box */
enum { LED_WAY_NONE, LED_WAY_SERIAL, LED_WAY_MODEM, LED_WAY_W5500, LED_WAY_BBA };
static inline uint32_t led_way_colour(int way) {
    switch (way) {
    case LED_WAY_SERIAL: return LED_BLUE;
    case LED_WAY_MODEM:  return LED_YELLOW;
    case LED_WAY_W5500:  return LED_CYAN;
    case LED_WAY_BBA:    return LED_WHITE;
    default:             return LED_OFF;
    }
}
/* way: how the Dreamcast is connected (NONE: not at all); setting_up: a call is being answered /
   PPP negotiated (way says which line) */
static inline uint32_t led_box(bool inet, bool link_up, int way, bool setting_up, bool act_dark, uint32_t now_ms) {
    if (way != LED_WAY_NONE) {
        uint32_t c = led_way_colour(way);
        if (setting_up) return now_ms % 250u < 125u ? c : LED_OFF;
        if (!inet) return now_ms % 1000u < 500u ? c : LED_RED;
        return act_dark ? LED_OFF : c;
    }
    if (!inet) return led__flash(now_ms) ? LED_RED : LED_OFF;
    if (!link_up) return led__flash(now_ms) ? LED_GREEN : LED_OFF;
    return LED_GREEN;
}
