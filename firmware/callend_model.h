/*
 * When does a call over the serial cable end without the Dreamcast saying so?
 *
 * A modem call ends when the modem loses the carrier; a session on the cable's W5500 ends when
 * the Dreamcast goes quiet. A serial PPP call had neither: it ended only when the Dreamcast sent
 * AT again, so after a reset or a power-off it stayed "up" for ever (DCNow! said online, and the
 * next game over the W5500 or the BBA port lost the home address to the dead call).
 *
 * The cable tells the ESP32 every second what the Dreamcast's port is doing (get link.mode:
 * serial | spi | offline) and where serial bytes go (link.route serial=esp32 | usb). The serial
 * port's pins are the SD/W5500 pins too, so a serial call cannot go on in "spi" mode. The call
 * is over (the carrier is lost) when, for CE_AWAY_MS in a row:
 *   - the port is "offline" (the Dreamcast is off) or "spi" (a W5500 / SD card program), or
 *   - serial bytes go to a computer on the cable's USB instead, or
 *   - nothing has come from the cable at all for CE_LINK_MS (the cable is gone or restarting).
 * A cable too old to report the mode never ends a call this way. Host-compilable (test_callend).
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define CE_AWAY_MS  2000u     /* two hello answers in a row */
#define CE_LINK_MS  5000u     /* the link counts as down after 3 s; a little more */

enum { CE_MODE_UNKNOWN = -1, CE_MODE_SERIAL = 0, CE_MODE_SPI = 1, CE_MODE_OFFLINE = 2 };

typedef struct { bool away; uint32_t since; uint8_t why; } ce_t;
enum { CE_WHY_NONE, CE_WHY_OFF, CE_WHY_SPI, CE_WHY_USB, CE_WHY_LINK };
static const char *const ce_why_text[] = { "", "the Dreamcast is off", "the Dreamcast's port is in SPI mode (another program)",
                                           "a computer on the cable's USB has the serial port", "nothing heard from the cable" };

/* mode: CE_MODE_*; route_here: serial bytes go to the ESP32; link_up: something came from the
   cable in the last 3 s. Returns the reason (CE_WHY_*) once the call should end, else 0. */
static inline int ce_step(ce_t *c, bool call, int mode, bool route_here, bool link_up, uint32_t now_ms) {
    uint8_t why = CE_WHY_NONE;
    if (!link_up) why = CE_WHY_LINK;
    else if (mode == CE_MODE_OFFLINE) why = CE_WHY_OFF;
    else if (mode == CE_MODE_SPI) why = CE_WHY_SPI;
    else if (mode == CE_MODE_SERIAL && !route_here) why = CE_WHY_USB;
    if (!call || why == CE_WHY_NONE) { c->away = false; c->why = CE_WHY_NONE; return 0; }
    if (!c->away || c->why != why) { c->away = true; c->since = now_ms; c->why = why; return 0; }
    uint32_t need = why == CE_WHY_LINK ? CE_LINK_MS : CE_AWAY_MS;
    if (now_ms - c->since < need) return 0;
    c->away = false;
    return why;
}
