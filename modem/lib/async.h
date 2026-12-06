/* dcmodem - asynchronous character framing over a synchronous bit pump (V.14 style, 8N1) */
#ifndef DCM_ASYNC_H
#define DCM_ASYNC_H

#include <stdint.h>

typedef int  (*async_get_byte_fn)(void *user);           /* returns -1 when nothing to send */
typedef void (*async_put_byte_fn)(void *user, uint8_t b);

typedef struct {
    async_get_byte_fn get_byte;
    void *user;
    uint16_t shift;      /* bits still to send, LSB first */
    int bits_left;
} async_tx_t;

typedef struct {
    async_put_byte_fn put_byte;
    void *user;
    uint16_t shift;
    int bit_pos;         /* -1 = hunting for start bit, -2 = waiting for a mark (resync) */
    int chars_since_fe;
    uint32_t framing_errors;
} async_rx_t;

void async_tx_init(async_tx_t *t, async_get_byte_fn fn, void *user);
int  async_tx_bit(void *t);              /* matches v22_get_bit_fn */
void async_rx_init(async_rx_t *r, async_put_byte_fn fn, void *user);
void async_rx_bit(void *r, int bit);     /* matches v22_put_bit_fn */

#endif
