/*
 * The DreamPi BBA Link question (dc99.net/bbalink, bba_link.py): a game patched by DC99 to use the
 * broadband adapter (Power Smash, Sega Tetris and the others whose patch knows the service) sends
 * the UDP text "DPBBA?" to port 9998 to learn that a DreamPi is in its path; the DreamPi answers
 * "DPBBA!" to the asker's address, port 9998 (not the asker's source port), and the game then
 * goes through it and the Dreamcast Live VPN. Without an answer the game keeps its normal
 * connection. This box answers the same way on its Dreamcast-side interfaces (the BBA port and
 * the cable's W5500), never on the uplink, as the DreamPi binds its answerer to the Dreamcast cable.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define DPBBA_PORT 9998
#define DPBBA_ANSWER     "DPBBA!"
#define DPBBA_ANSWER_LEN 6

/* answer this datagram? data: the UDP payload; from_dc_side: it came in on a Dreamcast-side
   interface; src: the asker's address (host order). The DreamPi checks the first six bytes only. */
static inline bool dpbba_answer(const uint8_t *data, size_t n, bool from_dc_side, uint32_t src) {
    if (!from_dc_side || n < 6 || !data) return false;
    if (src == 0 || src == 0xffffffffu || (src >> 28) == 0xE) return false;   /* nobody to answer: 0.0.0.0, broadcast, multicast */
    return memcmp(data, "DPBBA?", 6) == 0;
}
