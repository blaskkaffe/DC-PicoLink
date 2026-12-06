/*
 * 8 kHz full-duplex audio for the modem: PIO I2S slave + two endless DMA rings.
 *
 * The RX and TX DMA channels are paced by the same state machine, so their
 * positions move in lock-step. The modem loop reads RX blocks as they fill and
 * writes the matching TX block a fixed number of samples ahead of the TX DMA.
 * No interrupts are used, so nothing can preempt the DSP loop.
 */
#ifndef DCM_AUDIO_H
#define DCM_AUDIO_H

#include <stdint.h>
#include <stdbool.h>

#define AUDIO_RING_BITS 10                   /* 1024 samples = 128 ms per ring */
#define AUDIO_RING      (1u << AUDIO_RING_BITS)
#define AUDIO_BLOCK     40                   /* 5 ms */
#define AUDIO_TX_LEAD   (3 * AUDIO_BLOCK)    /* TX written this far ahead of RX: ~15 ms */

void audio_init(void);
/* Returns true and fills rx[AUDIO_BLOCK] when a new block is ready. Non-blocking. */
bool audio_poll_block(int16_t *rx);
/* Writes the TX block that corresponds to the RX block just returned. */
void audio_write_block(const int16_t *tx);
/* Number of times the DSP loop fell behind (RX ring overrun). */
uint32_t audio_overruns(void);

#endif
