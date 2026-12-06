/*
 * dcmodem - single-producer / single-consumer byte ring.
 *
 * Lock-free and safe between two cores (RP2350 core0 <-> core1) or between an
 * ISR and a thread, as long as exactly one side writes and one side reads.
 * Size must be a power of two.
 */
#ifndef DCM_SPSC_H
#define DCM_SPSC_H

#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint8_t *buf;
    uint32_t mask;
    volatile uint32_t head;      /* written by producer only */
    volatile uint32_t tail;      /* written by consumer only */
} spsc_t;

static inline void spsc_init(spsc_t *q, uint8_t *storage, uint32_t size_pow2)
{
    q->buf = storage;
    q->mask = size_pow2 - 1;
    q->head = q->tail = 0;
}

static inline uint32_t spsc_used(const spsc_t *q) { return q->head - q->tail; }
static inline uint32_t spsc_free(const spsc_t *q) { return q->mask + 1 - spsc_used(q); }

static inline int spsc_put(spsc_t *q, uint8_t b)
{
    uint32_t h = q->head;
    if (h - __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE) > q->mask) return 0;
    q->buf[h & q->mask] = b;
    __atomic_store_n(&q->head, h + 1, __ATOMIC_RELEASE);
    return 1;
}

static inline int spsc_get(spsc_t *q)
{
    uint32_t t = q->tail;
    if (__atomic_load_n(&q->head, __ATOMIC_ACQUIRE) == t) return -1;
    uint8_t b = q->buf[t & q->mask];
    __atomic_store_n(&q->tail, t + 1, __ATOMIC_RELEASE);
    return b;
}

static inline size_t spsc_write(spsc_t *q, const uint8_t *src, size_t n)
{
    size_t i = 0;
    while (i < n && spsc_put(q, src[i])) i++;
    return i;
}

static inline size_t spsc_read(spsc_t *q, uint8_t *dst, size_t n)
{
    size_t i = 0;
    int b;
    while (i < n && (b = spsc_get(q)) >= 0) dst[i++] = (uint8_t)b;
    return i;
}

#endif
