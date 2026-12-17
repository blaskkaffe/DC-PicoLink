/*
 * The two RGB LEDs (WS2812: the RP2040-Zero's on GPIO16, the ESP32-S3 SuperMini's on GPIO48) show
 * the same thing, in step: the box (ESP32) works out the state and sends it to the cable over the
 * link (LINK_CH_LED, led_pack/led_unpack); both draw it with led_render() on the box's clock.
 *
 * Colour = how the Dreamcast is connected (the Dreamcast menu's caption colours):
 *   orange USB modem, green serial cable, blue W5500 over the cable, magenta BBA socket.
 * Pattern = status, after common conventions (steady = a condition, flicker = traffic, slow blink =
 * in progress, breathing = standby, red = fault, counted red flashes = which fault):
 *   dim white breathing ............. ready, nothing connected (DCNow! chosen)
 *   ... + two white ticks per breath  ready, DCNet chosen
 *   colour, slow blink (1/2 s) ...... connecting (dialling, PPP starting)
 *   colour, bright steady ........... online through DCNow! (this box)
 *   ... + two white ticks every 3 s   online through DCNet
 *   brief dips to dim ............... data passing
 *   white flickers on top ........... the Dreamcast reads or writes the SD card
 *   orange, green, blue, magenta once  lamp test at start
 *   white, slow blink ............... firmware updating: don't unplug
 *   red flashes, then a 2 s pause ... fault: 1 no Internet, 2 no link between cable and box,
 *                                      3 link damaged (data fails its checks); a connection's colour
 *                                      stays steady between the flashes
 * Colours are 0xRRGGBB; led_grb() for the wire.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define LED_RGB(r, g, b) ((uint32_t)(r) << 16 | (uint32_t)(g) << 8 | (uint32_t)(b))
#define LED_OFF 0u
/* hues at full scale; led_level() scales them */
#define LED_H_ORANGE  LED_RGB(255, 80, 0)
#define LED_H_GREEN   LED_RGB(0, 255, 0)
#define LED_H_BLUE    LED_RGB(0, 0, 255)
#define LED_H_MAGENTA LED_RGB(255, 0, 255)
#define LED_H_WHITE   LED_RGB(255, 255, 255)
#define LED_H_RED     LED_RGB(255, 0, 0)
#define LED_HI 40u                                    /* bright, out of 255 (the LEDs sit close to the eye) */
#define LED_LO 6u                                     /* dim */

#define LED_ACT_DARK_MS 40u                           /* a data dip: this long */
#define LED_ACT_GAP_MS  120u                          /* then at least this long without one (~6 a second at most) */
#define LED_START_MS    1250u                         /* the lamp test: 4 colours, 250 ms each, then white */
#define LED_FRESH_MS    2500u                         /* the cable follows the box's state this long after the last one */

enum { LED_WAY_NONE, LED_WAY_MODEM, LED_WAY_SERIAL, LED_WAY_W5500, LED_WAY_BBA };
enum { LEDP_START, LEDP_IDLE, LEDP_CONNECTING, LEDP_ONLINE, LEDP_UPDATE };
enum { LEDF_NONE, LEDF_NO_INET, LEDF_NO_LINK, LEDF_LINK_BAD };

typedef struct { uint8_t way, phase, dcnet, fault; } led_state_t;

static inline uint32_t led_level(uint32_t hue, uint32_t lvl) {
    uint32_t r = (hue >> 16 & 255) * lvl / 255, g = (hue >> 8 & 255) * lvl / 255, b = (hue & 255) * lvl / 255;
    if (lvl && (hue >> 16 & 255) && !r) r = 1;        /* dim still shows every part of the hue */
    if (lvl && (hue >> 8 & 255) && !g) g = 1;
    if (lvl && (hue & 255) && !b) b = 1;
    return LED_RGB(r, g, b);
}
static inline uint32_t led_grb(uint32_t rgb) { return (rgb >> 8 & 0xFFu) << 16 | (rgb >> 16 & 0xFFu) << 8 | (rgb & 0xFFu); }

static inline uint32_t led_way_hue(int way) {
    switch (way) {
    case LED_WAY_MODEM:  return LED_H_ORANGE;
    case LED_WAY_SERIAL: return LED_H_GREEN;
    case LED_WAY_W5500:  return LED_H_BLUE;
    case LED_WAY_BBA:    return LED_H_MAGENTA;
    default:             return LED_H_WHITE;
    }
}

/* data dips (and SD flickers): count = any counter that moves with the traffic */
/* times as when the dip began, compared as time since (unsigned) and ended once seen past: a signed
   `now - next_ok` stopped the dips for 24.8 days after a long idle (constant USB power, 2026-12-17) */
typedef struct { uint32_t seen, at; bool init, dark, gap; } led_act_t;
static inline bool led_act_dark(led_act_t *a, uint32_t count, uint32_t now_ms) {
    if (!a->init) { a->init = true; a->seen = count; return false; }
    uint32_t age = now_ms - a->at;
    if (a->dark && age >= LED_ACT_DARK_MS) a->dark = false;
    if (a->gap && age >= LED_ACT_DARK_MS + LED_ACT_GAP_MS) a->gap = false;
    if (count != a->seen && !a->gap) { a->at = now_ms; a->dark = a->gap = true; }
    a->seen = count;
    return a->dark;
}

/* two short white ticks: DCNet */
static inline bool led__ticks(uint32_t t) { return t < 60u || (t >= 150u && t < 210u); }

/* the LED's colour at time t (the box's clock). dip: data passing; sd: an SD flicker now */
static inline uint32_t led_render(const led_state_t *s, uint32_t t, bool dip, bool sd) {
    /* faults first: n red flashes (200 ms each, 400 ms apart), then 2 s of the state below */
    if (s->fault >= LEDF_NO_INET && s->fault <= LEDF_LINK_BAD && s->phase != LEDP_START && s->phase != LEDP_UPDATE) {
        uint32_t n = s->fault, per = n * 400u + 2000u, u = t % per;
        if (u < n * 400u) return u % 400u < 200u ? led_level(LED_H_RED, LED_HI) : LED_OFF;
    }
    if (sd && s->phase != LEDP_START && s->phase != LEDP_UPDATE) return led_level(LED_H_WHITE, LED_HI);
    switch (s->phase) {
    case LEDP_START: {
        static const uint32_t seq[] = { LED_H_ORANGE, LED_H_GREEN, LED_H_BLUE, LED_H_MAGENTA, LED_H_WHITE };
        uint32_t i = t / 250u;
        return led_level(seq[i < 5 ? i : 4], i < 5 ? LED_HI : LED_LO);
    }
    case LEDP_UPDATE:
        return t % 1000u < 500u ? led_level(LED_H_WHITE, LED_HI) : LED_OFF;
    case LEDP_CONNECTING:
        if (s->fault) return led_level(led_way_hue(s->way), LED_HI);   /* steady between the fault's flashes */
        return t % 1000u < 500u ? led_level(led_way_hue(s->way), LED_HI) : LED_OFF;
    case LEDP_ONLINE:
        if (s->dcnet && led__ticks(t % 3000u)) return led_level(LED_H_WHITE, LED_HI);
        return led_level(led_way_hue(s->way), dip ? LED_LO : LED_HI);
    default: {                                        /* idle: breathing over 4 s, dim */
        if (s->fault) return LED_OFF;                 /* the fault's pause stays dark: the red count is the message */
        uint32_t u = t % 4000u;
        if (s->dcnet && u >= 1900u && led__ticks(u - 1900u)) return led_level(LED_H_WHITE, LED_HI);
        uint32_t tri = u < 2000u ? u : 4000u - u;     /* 0..2000 */
        return led_level(LED_H_WHITE, 1u + (LED_LO * 2u - 1u) * tri / 2000u);
    }
    }
}

/* ---- the link messages (LINK_CH_LED) ---- */
#define LED_MSG_STATE 1u                              /* box -> cable: the state and the box's clock */
#define LED_MSG_SD    2u                              /* cable -> box: the SD activity count */
static inline size_t led_pack(uint8_t o[9], const led_state_t *s, uint32_t clock_ms) {
    o[0] = LED_MSG_STATE; o[1] = s->way; o[2] = s->phase; o[3] = s->dcnet; o[4] = s->fault;
    o[5] = (uint8_t)clock_ms; o[6] = (uint8_t)(clock_ms >> 8); o[7] = (uint8_t)(clock_ms >> 16); o[8] = (uint8_t)(clock_ms >> 24);
    return 9;
}
static inline bool led_unpack(const uint8_t *p, size_t n, led_state_t *s, uint32_t *clock_ms) {
    if (n < 9 || p[0] != LED_MSG_STATE || p[1] > LED_WAY_BBA || p[2] > LEDP_UPDATE || p[4] > LEDF_LINK_BAD) return false;
    s->way = p[1]; s->phase = p[2]; s->dcnet = p[3] ? 1 : 0; s->fault = p[4];
    *clock_ms = (uint32_t)p[5] | (uint32_t)p[6] << 8 | (uint32_t)p[7] << 16 | (uint32_t)p[8] << 24;
    return true;
}
static inline size_t led_pack_sd(uint8_t o[5], uint32_t count) {
    o[0] = LED_MSG_SD; o[1] = (uint8_t)count; o[2] = (uint8_t)(count >> 8); o[3] = (uint8_t)(count >> 16); o[4] = (uint8_t)(count >> 24);
    return 5;
}
static inline bool led_unpack_sd(const uint8_t *p, size_t n, uint32_t *count) {
    if (n < 5 || p[0] != LED_MSG_SD) return false;
    *count = (uint32_t)p[1] | (uint32_t)p[2] << 8 | (uint32_t)p[3] << 16 | (uint32_t)p[4] << 24;
    return true;
}

/* the box's state from what it knows. way/setting_up: from a call or the active interface; dcnet:
   the call's service, or the switch when idle; updating: a firmware upload is running */
static inline led_state_t led_box_state(uint32_t since_boot_ms, bool updating, bool inet, bool link_up,
                                        int way, bool setting_up, bool dcnet) {
    led_state_t s = { (uint8_t)way, LEDP_IDLE, (uint8_t)(dcnet ? 1 : 0), LEDF_NONE };
    if (since_boot_ms < LED_START_MS) { s.phase = LEDP_START; return s; }
    if (updating) { s.phase = LEDP_UPDATE; return s; }
    s.phase = way == LED_WAY_NONE ? LEDP_IDLE : setting_up ? LEDP_CONNECTING : LEDP_ONLINE;
    s.fault = !link_up ? LEDF_NO_LINK : !inet ? LEDF_NO_INET : LEDF_NONE;
    return s;
}

/* the cable's state: the box's while it is fresh and the link is up, else its own view */
static inline led_state_t led_cable_state(bool box_fresh, const led_state_t *box, uint32_t since_boot_ms, bool link_up, bool link_damaged) {
    if (since_boot_ms < LED_START_MS) { led_state_t s = { LED_WAY_NONE, LEDP_START, 0, LEDF_NONE }; return s; }
    if (box_fresh && link_up) return *box;
    led_state_t s = { LED_WAY_NONE, LEDP_IDLE, 0, (uint8_t)(link_damaged ? LEDF_LINK_BAD : LEDF_NO_LINK) };
    return s;
}
