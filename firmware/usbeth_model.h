/*
 * USB Ethernet adapters (esp32/main/usbeth.c): what a device's configuration descriptor offers
 * for CDC-ECM, its MAC address string, and which adapters need their second configuration.
 * Host-testable: tests/test_usbeth.c. Needs <stdint.h>, <stdbool.h>, <string.h>.
 */
#pragma once

typedef struct { int comm, data, alt, mac; uint8_t in, out, intr; uint16_t mps_out, mps_int; } ecm_t;

/* the ECM communication interface (CDC 0x02/0x06, its iMACAddress and interrupt endpoint) and the
   data interface's alternate setting with a bulk IN and OUT endpoint; false if not ECM */
static inline bool ecm_find(const uint8_t *p, size_t total, ecm_t *e) {
    const uint8_t *end = p + total;
    memset(e, 0, sizeof *e); e->comm = e->data = e->mac = -1;
    int itf = -1, alt = 0, cls = -1, sub = -1;
    uint8_t in = 0, out = 0; uint16_t mo = 0;
    while (p + 2 <= end && p[0] >= 2 && p + p[0] <= end) {
        if (p[1] == 0x04 && p[0] >= 9) {                                       /* interface */
            itf = p[2]; alt = p[3]; cls = p[5]; sub = p[6]; in = out = 0;
            if (cls == 0x02 && sub == 0x06 && e->comm < 0) e->comm = itf;      /* CDC, ECM */
        } else if (p[1] == 0x24 && p[0] >= 13 && p[2] == 0x0F && itf == e->comm && e->comm >= 0) {
            e->mac = p[3];                                                     /* Ethernet functional: iMACAddress */
        } else if (p[1] == 0x05 && p[0] >= 7) {                                /* endpoint */
            uint8_t a = p[2], type = p[3] & 3; uint16_t mps = (uint16_t)(p[4] | p[5] << 8) & 0x7FF;
            if (itf == e->comm && e->comm >= 0 && type == 3 && (a & 0x80)) { e->intr = a; e->mps_int = mps; }
            if (cls == 0x0A && type == 2) {
                if (a & 0x80) in = a; else { out = a; mo = mps; }
                if (in && out && e->data < 0) { e->data = itf; e->alt = alt; e->in = in; e->out = out; e->mps_out = mo; }
            }
        }
        p += p[0];
    }
    return e->comm >= 0 && e->data >= 0;
}

/* the iMACAddress string descriptor (UTF-16LE, 12 hex digits) -> 6 bytes */
static inline bool ecm_mac_parse(const uint8_t *d, size_t n, uint8_t mac[6]) {
    if (n < 2 + 24 || d[1] != 0x03) return false;
    for (int i = 0; i < 6; i++) {
        int v = 0;
        for (int j = 0; j < 2; j++) {
            char c = (char)d[2 + (i * 2 + j) * 2];
            int x = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (x < 0) return false;
            v = v * 16 + x;
        }
        mac[i] = (uint8_t)v;
    }
    return true;
}

/* Realtek RTL8152/8153/8156 and relabels: configuration 2 is ECM (1 is Realtek's own protocol) */
static inline bool ecm_config_for(uint16_t vid, uint16_t pid, uint8_t nconf, uint8_t *cfg) {
    static const uint32_t ids[] = {
        0x0BDA8152, 0x0BDA8153, 0x0BDA8155, 0x0BDA8156,           /* Realtek */
        0x23570601, 0x23570602,                                   /* TP-Link UE300 / UE200 */
        0x17EF7205, 0x17EF720C, 0x17EF7214, 0x17EF721E, 0x17EF3069, 0x17EF3082, 0x17EFA387,   /* Lenovo */
        0x045E07AB, 0x045E07C6, 0x045E0927,                       /* Microsoft */
        0x04E8A101, 0x13B10041,                                   /* Samsung, Linksys */
    };
    uint32_t id = (uint32_t)vid << 16 | pid;
    if (nconf < 2) return false;
    for (size_t i = 0; i < sizeof ids / sizeof ids[0]; i++) if (ids[i] == id) { *cfg = 2; return true; }
    return false;
}
