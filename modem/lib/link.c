#include "link.h"

uint16_t link_crc16(const uint8_t *p, size_t n, uint16_t crc)
{
    while (n--) {
        crc ^= (uint16_t)(*p++) << 8;
        for (int i = 0; i < 8; i++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

static size_t put_stuffed(uint8_t *out, size_t o, uint8_t b)
{
    if (b == LINK_FLAG || b == LINK_ESC) {
        out[o++] = LINK_ESC;
        out[o++] = b ^ 0x20;
    } else {
        out[o++] = b;
    }
    return o;
}

size_t link_encode(uint8_t type, const uint8_t *payload, size_t len, uint8_t *out)
{
    if (len > LINK_MAX_PAYLOAD) len = LINK_MAX_PAYLOAD;
    uint16_t crc = link_crc16(&type, 1, 0xFFFF);
    crc = link_crc16(payload, len, crc);
    size_t o = 0;
    out[o++] = LINK_FLAG;
    o = put_stuffed(out, o, type);
    for (size_t i = 0; i < len; i++) o = put_stuffed(out, o, payload[i]);
    o = put_stuffed(out, o, (uint8_t)crc);
    o = put_stuffed(out, o, (uint8_t)(crc >> 8));
    out[o++] = LINK_FLAG;
    return o;
}

void link_dec_init(link_dec_t *d)
{
    d->n = 0;
    d->esc = d->in_frame = false;
    d->crc_errors = d->overflows = 0;
}

static void finish(link_dec_t *d, link_frame_fn fn, void *user)
{
    if (d->n >= 3) {
        uint16_t crc = link_crc16(d->buf, d->n - 2, 0xFFFF);
        uint16_t got = (uint16_t)(d->buf[d->n - 2] | (d->buf[d->n - 1] << 8));
        if (crc == got) fn(user, d->buf[0], d->buf + 1, d->n - 3);
        else d->crc_errors++;
    }
    d->n = 0;
    d->esc = false;
}

void link_dec_feed(link_dec_t *d, const uint8_t *p, size_t n, link_frame_fn fn, void *user)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t b = p[i];
        if (b == LINK_FLAG) {
            if (d->in_frame) finish(d, fn, user);
            d->in_frame = true;          /* a flag both ends one frame and starts the next */
            d->n = 0;
            d->esc = false;
            continue;
        }
        if (!d->in_frame) continue;
        if (b == LINK_ESC) { d->esc = true; continue; }
        if (d->esc) { b ^= 0x20; d->esc = false; }
        if (d->n >= sizeof(d->buf)) {    /* too long: drop until the next flag */
            d->overflows++;
            d->in_frame = false;
            d->n = 0;
            continue;
        }
        d->buf[d->n++] = b;
    }
}
