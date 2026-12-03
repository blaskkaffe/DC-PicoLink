/*
 * Does the computer on the cable's USB serve the Dreamcast's network?
 *
 * A computer that only powers the cable (a laptop, a phone, a hub on a PC) still mounts it, and
 * its USB network interface exists, but nothing behind it hands out addresses or routes. W5500
 * traffic used to go there whenever the cable was mounted, so games found no network while an
 * ESP32 was right next to it. Now the cable asks: every UN_PROBE_MS it sends a DHCP DISCOVER of
 * its own on the USB network (its own MAC, never a REQUEST, so no lease is taken). A computer set
 * up for the Dreamcast answers with an OFFER: DreamPi's dcusb0 (dnsmasq), Windows ICS, macOS
 * Internet Sharing, NetworkManager "shared". Only then does W5500 traffic go to USB; otherwise to
 * the ESP32 when one is linked (without an ESP32 USB stays the only way, as before).
 * The answer counts for UN_KEEP_MS; it is asked again every UN_RECHECK_MS. The route only changes
 * while no W5500 session is open, so a game is never moved half way.
 * Host-compilable: tests/test_usbnet.c.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define UN_PROBE_MS    5000u     /* no answer yet: ask this often */
#define UN_RECHECK_MS 20000u     /* answered: ask again this often */
#define UN_KEEP_MS    65000u     /* an answer counts this long (three missed rechecks) */
#define UN_FRAME_LEN    342u     /* Ethernet + IP + UDP + BOOTP (300) */

typedef struct {
    uint8_t mac[6];
    uint32_t xid;
    bool mounted, asked_once, serving, to_usb;
    uint32_t last_probe, last_answer;
    uint32_t probes, answers;
} un_t;

static inline void un_init(un_t *u, const uint8_t mac[6], uint32_t xid) {
    memset(u, 0, sizeof *u);
    memcpy(u->mac, mac, 6);
    u->xid = xid;
}

static inline uint16_t un__sum(const uint8_t *p, size_t n) {
    uint32_t s = 0;
    for (size_t i = 0; i + 1 < n; i += 2) s += (uint32_t)p[i] << 8 | p[i + 1];
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)~s;
}

/* the DISCOVER, broadcast flag set (the OFFER comes back broadcast: no address needed) */
static inline size_t un_discover(const un_t *u, uint8_t *f) {
    memset(f, 0, UN_FRAME_LEN);
    memset(f, 0xFF, 6); memcpy(f + 6, u->mac, 6); f[12] = 0x08; f[13] = 0x00;
    uint8_t *ip = f + 14, *udp = ip + 20, *b = udp + 8;
    ip[0] = 0x45; ip[2] = (uint8_t)((UN_FRAME_LEN - 14) >> 8); ip[3] = (uint8_t)(UN_FRAME_LEN - 14);
    ip[8] = 64; ip[9] = 17; memset(ip + 16, 0xFF, 4);
    uint16_t c = un__sum(ip, 20); ip[10] = (uint8_t)(c >> 8); ip[11] = (uint8_t)c;
    udp[1] = 68; udp[3] = 67; udp[4] = (uint8_t)((UN_FRAME_LEN - 34) >> 8); udp[5] = (uint8_t)(UN_FRAME_LEN - 34);   /* checksum 0: none */
    b[0] = 1; b[1] = 1; b[2] = 6;
    b[4] = (uint8_t)(u->xid >> 24); b[5] = (uint8_t)(u->xid >> 16); b[6] = (uint8_t)(u->xid >> 8); b[7] = (uint8_t)u->xid;
    b[10] = 0x80;                                   /* broadcast */
    memcpy(b + 28, u->mac, 6);
    b[236] = 99; b[237] = 130; b[238] = 83; b[239] = 99;   /* magic cookie */
    b[240] = 53; b[241] = 1; b[242] = 1;            /* DHCPDISCOVER */
    b[243] = 255;
    return UN_FRAME_LEN;
}

/* a frame from the computer: the OFFER (or ACK/NAK) to our DISCOVER? */
static inline bool un_is_answer(const un_t *u, const uint8_t *f, size_t n) {
    if (n < 14 + 20 + 8 + 240 || f[12] != 0x08 || f[13] != 0x00) return false;
    const uint8_t *ip = f + 14;
    size_t hl = (size_t)(ip[0] & 15) * 4;
    if ((ip[0] >> 4) != 4 || hl < 20 || ip[9] != 17 || n < 14 + hl + 8 + 240) return false;
    const uint8_t *udp = ip + hl, *b = udp + 8;
    if (udp[0] != 0 || udp[1] != 67 || udp[2] != 0 || udp[3] != 68 || b[0] != 2) return false;
    uint32_t x = (uint32_t)b[4] << 24 | (uint32_t)b[5] << 16 | (uint32_t)b[6] << 8 | b[7];
    return x == u->xid && !memcmp(b + 28, u->mac, 6);
}

/* every pass of the main loop. mounted: a computer mounted the cable (not an ESP32 as USB host);
   dc_session: a W5500 socket is open; esp32: the ESP32 link is up. Returns true when a DISCOVER
   is due now (the caller sends un_discover() and calls un_sent()). u->to_usb: where W5500 goes. */
static inline bool un_step(un_t *u, bool mounted, bool dc_session, bool esp32, uint32_t now) {
    if (!mounted) { u->mounted = u->serving = u->asked_once = false; }
    else if (!u->mounted) { u->mounted = true; u->asked_once = false; }
    if (u->serving && now - u->last_answer > UN_KEEP_MS) u->serving = false;
    bool want = mounted && (u->serving || !esp32);
    if (!dc_session || !(u->to_usb ? mounted : esp32)) u->to_usb = want;   /* never moved during a game, unless its way is gone */
    if (!mounted) return false;
    uint32_t every = u->serving ? UN_RECHECK_MS : UN_PROBE_MS;
    if (u->asked_once && now - u->last_probe < every) return false;
    u->xid++;                                       /* a new question: an answer must name this one */
    return true;
}
static inline void un_sent(un_t *u, uint32_t now) { u->asked_once = true; u->last_probe = now; u->probes++; }
static inline void un_answer(un_t *u, uint32_t now) { u->serving = true; u->last_answer = now; u->answers++; }
