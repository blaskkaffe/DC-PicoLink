#include "async.h"
#include <string.h>

void async_tx_init(async_tx_t *t, async_get_byte_fn fn, void *user)
{
    memset(t, 0, sizeof(*t));
    t->get_byte = fn;
    t->user = user;
}

int async_tx_bit(void *p)
{
    async_tx_t *t = p;
    if (t->bits_left == 0) {
        int b = t->get_byte ? t->get_byte(t->user) : -1;
        if (b < 0) return 1;                                   /* idle: mark */
        t->shift = (uint16_t)(((unsigned)b << 1) | 0x200u);    /* start(0) + 8 data + stop(1) */
        t->bits_left = 10;
    }
    int bit = t->shift & 1;
    t->shift >>= 1;
    t->bits_left--;
    return bit;
}

void async_rx_init(async_rx_t *r, async_put_byte_fn fn, void *user)
{
    memset(r, 0, sizeof(*r));
    r->put_byte = fn;
    r->user = user;
    r->bit_pos = -1;
    r->chars_since_fe = 8;
}

void async_rx_bit(void *p, int bit)
{
    async_rx_t *r = p;
    if (r->bit_pos == -2) {                                  /* resync: wait for a mark */
        if (bit == 1) r->bit_pos = -1;
        return;
    }
    if (r->bit_pos < 0) {
        if (bit == 0) { r->bit_pos = 0; r->shift = 0; }        /* start bit */
        return;
    }
    if (r->bit_pos < 8) {
        r->shift |= (uint16_t)(bit << r->bit_pos);
        r->bit_pos++;
        return;
    }
    /* stop bit position */
    r->chars_since_fe++;
    if (bit == 1) {
        if (r->put_byte) r->put_byte(r->user, (uint8_t)r->shift);
        r->bit_pos = -1;
        return;
    }
    r->framing_errors++;
    if (r->chars_since_fe >= 8) {
        /* V.14: a fast sender may delete one stop bit in eight characters.
         * Accept the byte and treat this 0 as the next start bit. */
        if (r->put_byte) r->put_byte(r->user, (uint8_t)r->shift);
        r->bit_pos = 0;
        r->shift = 0;
    } else {
        /* Too frequent to be stop-bit deletion: we are misframed (after a
         * bit error with back-to-back characters). Drop the byte and wait
         * for a mark before hunting for the next start bit. */
        r->bit_pos = -2;
    }
    r->chars_since_fe = 0;
}
