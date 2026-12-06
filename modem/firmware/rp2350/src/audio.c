#include "audio.h"
#include "board.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/regs/dma.h"
#include "i2s_duplex.pio.h"

#define RING_BYTES_BITS (AUDIO_RING_BITS + 2)          /* 32-bit words */
#define DMA_ENDLESS ((DMA_CH0_TRANS_COUNT_MODE_VALUE_ENDLESS << DMA_CH0_TRANS_COUNT_MODE_LSB) | 1u)

static uint32_t rx_ring[AUDIO_RING] __attribute__((aligned(AUDIO_RING * 4)));
static uint32_t tx_ring[AUDIO_RING] __attribute__((aligned(AUDIO_RING * 4)));
static int rx_dma, tx_dma;
static uint32_t rpos;              /* next RX sample to hand to the modem (free-running) */
static uint32_t last_block;        /* start index of the block last returned */
static uint32_t overruns;

void audio_init(void)
{
    PIO pio = AUDIO_PIO;
    uint sm = (uint)pio_claim_unused_sm(pio, true);
    uint offset = pio_add_program(pio, &i2s_duplex_program);
    i2s_duplex_program_init(pio, sm, offset, PIN_I2S_ADCDAT, PIN_I2S_DACDAT);

    for (uint i = 0; i < AUDIO_RING; i++) { rx_ring[i] = 0; tx_ring[i] = 0; }

    rx_dma = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config((uint)rx_dma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_ring(&c, true, RING_BYTES_BITS);
    channel_config_set_dreq(&c, pio_get_dreq(pio, sm, false));
    dma_channel_configure((uint)rx_dma, &c, rx_ring, &pio->rxf[sm], DMA_ENDLESS, true);

    tx_dma = dma_claim_unused_channel(true);
    c = dma_channel_get_default_config((uint)tx_dma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_ring(&c, false, RING_BYTES_BITS);
    channel_config_set_dreq(&c, pio_get_dreq(pio, sm, true));
    dma_channel_configure((uint)tx_dma, &c, &pio->txf[sm], tx_ring, DMA_ENDLESS, true);

    /* Both rings start at index 0 and are paced by the same frame clock, so
     * TX index == RX index + (TX FIFO depth) from here on. */
    rpos = 0;
    pio_sm_set_enabled(pio, sm, true);
}

static inline uint32_t rx_write_index(void)
{
    return (uint32_t)((dma_channel_hw_addr((uint)rx_dma)->write_addr - (uintptr_t)rx_ring) >> 2) & (AUDIO_RING - 1);
}

bool audio_poll_block(int16_t *rx)
{
    uint32_t w = rx_write_index();
    uint32_t avail = (w - rpos) & (AUDIO_RING - 1);
    if (avail < AUDIO_BLOCK) return false;
    if (avail > AUDIO_RING - AUDIO_TX_LEAD - 2 * AUDIO_BLOCK) {
        /* We fell behind by most of a ring: skip ahead rather than process stale audio. */
        overruns++;
        rpos = (w - AUDIO_BLOCK) & (AUDIO_RING - 1);
    }
    for (int i = 0; i < AUDIO_BLOCK; i++)
        rx[i] = (int16_t)(rx_ring[(rpos + (uint32_t)i) & (AUDIO_RING - 1)] & 0xFFFFu);
    last_block = rpos;
    rpos = (rpos + AUDIO_BLOCK) & (AUDIO_RING - 1);
    return true;
}

void audio_write_block(const int16_t *tx)
{
    uint32_t base = last_block + AUDIO_TX_LEAD;
    for (int i = 0; i < AUDIO_BLOCK; i++)
        tx_ring[(base + (uint32_t)i) & (AUDIO_RING - 1)] = (uint32_t)(uint16_t)tx[i] << 16;
}

uint32_t audio_overruns(void) { return overruns; }
