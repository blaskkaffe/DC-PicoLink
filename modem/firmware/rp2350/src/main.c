/*
 * dcmodem firmware for the modem MCU (RP2350), two-chip build (Option B).
 *
 * core 0: real-time only. Polls the audio DMA ring, runs the line controller
 *         (dial tone, DTMF/pulse, V.22bis answer modem) on 5 ms blocks.
 *         No interrupts are enabled on this core.
 * core 1: link to the ESP32-S3 over a PIO UART (framed, see lib/link.h), moves
 *         Dreamcast data between the line FIFOs and the link, forwards
 *         events, applies configuration.
 *
 * Merging into Option A: core 1's job is replaced by the network stack
 * calling line_read()/line_write() directly; core 0 stays as it is.
 */
#include <string.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/clocks.h"
#include "hardware/pio.h"
#include "hardware/sync.h"
#include "hardware/dma.h"
#include "hardware/regs/dma.h"
#include "hardware/watchdog.h"
#include "board.h"
#include "audio.h"
#include "codec_wm8731.h"
#include "linectl.h"
#include "link.h"
#include "spsc.h"
#include "link_uart.pio.h"

#define FW_ID "dcmodem-rp2350 m2"

static line_t line;

/* core 0 -> core 1: encoded events (u8 type, i32 arg, u8 len, text) */
static spsc_t ev_q;
static uint8_t ev_buf[1024];
/* core 0 -> core 1: audio tap (rx block then tx block, int16) */
static spsc_t tap_q;
static uint8_t tap_buf[16384];
static volatile bool tap_on;
/* core 1 -> core 0: configuration (u8 key, i32 value) applied while on-hook */
static spsc_t cfg_q;
static uint8_t cfg_buf[256];

/* ---------------------------------------------------------------- core 0 */

static void on_line_event(void *user, line_event_t ev, int arg, const char *str)
{
    (void)user;
    size_t len = str ? strlen(str) : 0;
    if (len > 64) len = 64;
    if (spsc_free(&ev_q) < 6 + len) return;          /* drop rather than block the DSP */
    uint8_t rec[6];
    rec[0] = (uint8_t)ev;
    link_put_i32(&rec[1], arg);
    rec[5] = (uint8_t)len;
    spsc_write(&ev_q, rec, 6);
    if (len) spsc_write(&ev_q, (const uint8_t *)str, len);
}

static void line_feed(void *user, bool on)
{
    (void)user;
    gpio_put(PIN_LINE_FEED, on);
}

static void apply_config(void)
{
    if (line.state != LINE_ONHOOK) return;           /* only between calls */
    while (spsc_used(&cfg_q) >= 5) {
        uint8_t r[5];
        spsc_read(&cfg_q, r, 5);
        int32_t v = link_get_i32(&r[1]);
        line_config_t c = line.cfg;
        switch (r[0]) {
        case LINK_KEY_MAX_RATE:
            /* <= 2400: V.22bis only; above: V.32bis up to that rate, V.22bis as fallback */
            c.v32_enable = v > 2400;
            c.max_rate = v == 1200 ? 1200 : 2400;
            c.v32_rates = V32_RATE_4800;
            if (v >= 7200) c.v32_rates |= V32_RATE_7200;
            if (v >= 9600) c.v32_rates |= V32_RATE_9600;
            if (v >= 12000) c.v32_rates |= V32_RATE_12000;
            if (v >= 14400) c.v32_rates |= V32_RATE_14400;
            break;
        case LINK_KEY_TX_LEVEL_DB10:    c.tx_dbfs = (float)v / 10.0f; break;
        case LINK_KEY_DIGIT_TIMEOUT_MS: c.digit_timeout_ms = v; break;
        case LINK_KEY_BLIND_ANSWER_MS:  c.blind_answer_ms = v; break;
        case LINK_KEY_REGION:           c.region = (dialtone_region_t)v; break;
        case LINK_KEY_ANS_TONE_MS:      c.ans_tone_ms = v; break;
        case LINK_KEY_V8_ENABLE:        c.v8_enable = v != 0; break;
        default: continue;
        }
        line_set_config(&line, &c);
    }
}

static inline bool hook_offhook(void)
{
    bool level = gpio_get(PIN_HOOK);
    return PIN_HOOK_ACTIVE_LOW ? !level : level;
}

static void core1_main(void);
static volatile bool codec_found;

int main(void)
{
    /* GPIO */
    gpio_init(PIN_DSP_LOAD);  gpio_set_dir(PIN_DSP_LOAD, GPIO_OUT);
    gpio_init(PIN_LINE_FEED); gpio_set_dir(PIN_LINE_FEED, GPIO_OUT); gpio_put(PIN_LINE_FEED, 1);
    gpio_init(PIN_HOOK);      gpio_set_dir(PIN_HOOK, GPIO_IN);       gpio_pull_up(PIN_HOOK);

    /* 12.000 MHz codec master clock from the crystal */
    clock_gpio_init(PIN_MCLK, CLOCKS_CLK_GPOUT0_CTRL_AUXSRC_VALUE_XOSC_CLKSRC, 1);
    sleep_ms(10);
    bool codec_ok = codec_init();

    spsc_init(&ev_q, ev_buf, sizeof ev_buf);
    spsc_init(&cfg_q, cfg_buf, sizeof cfg_buf);
    spsc_init(&tap_q, tap_buf, sizeof tap_buf);

    line_config_t cfg;
    line_config_defaults(&cfg);
    cfg.event = on_line_event;
    cfg.line_feed = line_feed;
    line_init(&line, &cfg);

    codec_found = codec_ok;
    multicore_launch_core1(core1_main);
    on_line_event(NULL, LEV_STATE, codec_ok ? 1 : -1, codec_ok ? "codec ok" : "CODEC NOT RESPONDING");

    audio_init();
    watchdog_enable(250, true);                      /* reboot if the DSP loop ever stalls */

    int16_t rx[AUDIO_BLOCK], tx[AUDIO_BLOCK];
    uint32_t blocks = 0;
    for (;;) {
        if (!audio_poll_block(rx)) {
            tight_loop_contents();
            continue;
        }
        gpio_put(PIN_DSP_LOAD, 1);
        line_process(&line, rx, tx, AUDIO_BLOCK, hook_offhook());
        audio_write_block(tx);
        gpio_put(PIN_DSP_LOAD, 0);
        watchdog_update();
        if (tap_on && spsc_free(&tap_q) >= 6 * AUDIO_BLOCK) {
            spsc_write(&tap_q, (const uint8_t *)rx, 2 * AUDIO_BLOCK);    /* little-endian int16 */
            spsc_write(&tap_q, (const uint8_t *)tx, 2 * AUDIO_BLOCK);
            spsc_write(&tap_q, (const uint8_t *)line.clean, 2 * AUDIO_BLOCK);
        }
        apply_config();
        blocks++;
    }
}

/* ---------------------------------------------------------------- core 1 */

#define URX_BITS 11                                   /* 2 KB UART receive ring */
static uint8_t urx_ring[1u << URX_BITS] __attribute__((aligned(1u << URX_BITS)));
static int urx_dma;
static uint32_t urx_pos;
static link_dec_t dec;
static uint utx_sm, urx_sm;

static void link_send(uint8_t type, const uint8_t *p, size_t n)
{
    static uint8_t wire[LINK_MAX_WIRE];
    size_t len = link_encode(type, p, n, wire);
    for (size_t i = 0; i < len; i++)
        pio_sm_put_blocking(LINK_PIO, utx_sm, wire[i]);
}

/* The Zero's RGB LED (WS2812 on PIN_LED_WS2812), bit-banged on this core like
 * PicoLink does it: 24 bits in ~30 us, only when the colour changes.
 *   red: codec not answering   dim blue: on-hook   amber: off-hook, dialling,
 *   training   green: data mode   off: disconnected */
static void led_put(uint32_t grb)
{
    uint32_t c = clock_get_hz(clk_sys) / 1000000u;               /* cycles per us */
    uint32_t t0h = c * 35u / 100u, t1h = c * 80u / 100u, tb = c * 125u / 100u;
    uint32_t irq = save_and_disable_interrupts();
    for (int i = 23; i >= 0; i--) {
        uint32_t h = (grb >> i) & 1u ? t1h : t0h;
        sio_hw->gpio_set = 1u << PIN_LED_WS2812;
        busy_wait_at_least_cycles(h);
        sio_hw->gpio_clr = 1u << PIN_LED_WS2812;
        busy_wait_at_least_cycles(tb - h);
    }
    restore_interrupts(irq);
}

static void led_task(void)
{
    static uint32_t shown = 0xFFFFFFFFu;
    static absolute_time_t next;
    if (!time_reached(next)) return;
    next = make_timeout_time_ms(20);                              /* also keeps the >280 us reset gap */
    uint32_t grb;                                                 /* G, R, B */
    if (!codec_found)                        grb = 0x002000;
    else switch (line.state) {
        case LINE_ONHOOK:       grb = 0x000004; break;
        case LINE_DATA:         grb = 0x200000; break;
        case LINE_DISCONNECTED: grb = 0x000000; break;
        default:                grb = 0x0C1800; break;
    }
    if (grb != shown) { led_put(grb); shown = grb; }
}

static void send_status(void)
{
    uint8_t p[11];
    p[0] = (uint8_t)line.state;
    uint16_t rate = (uint16_t)line_rate(&line);
    p[1] = (uint8_t)rate; p[2] = (uint8_t)(rate >> 8);
    link_put_i32(&p[3], (int32_t)(line.overruns + audio_overruns()));
    link_put_i32(&p[7], (int32_t)line_write_space(&line));
    link_send(LINK_STATUS, p, sizeof p);
}

static void on_frame(void *user, uint8_t type, const uint8_t *p, size_t n)
{
    (void)user;
    switch (type) {
    case LINK_DATA:
        /* The ESP must respect fifo-free from STATUS; extra bytes are dropped here. */
        line_write(&line, p, n);
        break;
    case LINK_PING:
        link_send(LINK_PONG, p, n);
        break;
    case LINK_HANGUP:
        line_hangup(&line);
        break;
    case LINK_SET:
        if (n >= 5 && p[0] == LINK_KEY_TAP) { tap_on = link_get_i32(&p[1]) != 0; break; }   /* any time */
        if (n >= 5 && spsc_free(&cfg_q) >= 5) spsc_write(&cfg_q, p, 5);
        break;
    case LINK_GET_STATUS:
        send_status();
        break;
    default:
        break;
    }
}

static void uart_rx_dma_init(void)
{
    urx_dma = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config((uint)urx_dma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_ring(&c, true, URX_BITS);
    channel_config_set_dreq(&c, pio_get_dreq(LINK_PIO, urx_sm, false));
    /* the byte is in bits 31..24 of the FIFO word: read just that byte lane */
    dma_channel_configure((uint)urx_dma, &c, urx_ring, (const volatile uint8_t *)&LINK_PIO->rxf[urx_sm] + 3,
                          (DMA_CH0_TRANS_COUNT_MODE_VALUE_ENDLESS << DMA_CH0_TRANS_COUNT_MODE_LSB) | 1u, true);
    urx_pos = 0;
}

static void poll_uart_rx(void)
{
    uint32_t w = (uint32_t)(dma_channel_hw_addr((uint)urx_dma)->write_addr - (uintptr_t)urx_ring) & ((1u << URX_BITS) - 1);
    while (urx_pos != w) {
        uint32_t end = w > urx_pos ? w : (1u << URX_BITS);
        link_dec_feed(&dec, &urx_ring[urx_pos], end - urx_pos, on_frame, NULL);
        urx_pos = end & ((1u << URX_BITS) - 1);
    }
}

static void core1_main(void)
{
    gpio_init(PIN_LED_WS2812);
    gpio_set_dir(PIN_LED_WS2812, GPIO_OUT);
    gpio_put(PIN_LED_WS2812, 0);

    utx_sm = (uint)pio_claim_unused_sm(LINK_PIO, true);
    urx_sm = (uint)pio_claim_unused_sm(LINK_PIO, true);
    link_uart_tx_program_init(LINK_PIO, utx_sm, pio_add_program(LINK_PIO, &link_uart_tx_program), PIN_LINK_TX, LINK_BAUD);
    link_uart_rx_program_init(LINK_PIO, urx_sm, pio_add_program(LINK_PIO, &link_uart_rx_program), PIN_LINK_RX, LINK_BAUD);
    uart_rx_dma_init();
    link_dec_init(&dec);

    uint8_t hello[1 + sizeof FW_ID];
    hello[0] = LINK_PROTOCOL_VERSION;
    memcpy(&hello[1], FW_ID, sizeof FW_ID - 1);
    link_send(LINK_HELLO, hello, sizeof hello - 1);

    absolute_time_t next_status = make_timeout_time_ms(1000);
    absolute_time_t next_credit = get_absolute_time();
    uint32_t last_credit = 0;
    for (;;) {
        poll_uart_rx();
        led_task();

        /* Dreamcast -> network. Sent as soon as bytes exist: at 2400 bit/s a
         * byte arrives every 4 ms, so batching would only add latency. */
        uint8_t buf[128];
        size_t k = line_read(&line, buf, sizeof buf);
        if (k) link_send(LINK_DATA, buf, k);

        /* events */
        while (spsc_used(&ev_q) >= 6) {
            uint8_t rec[6 + 64];
            spsc_read(&ev_q, rec, 6);
            size_t len = rec[5];
            if (len) spsc_read(&ev_q, rec + 6, len);
            uint8_t p[5 + 64];
            p[0] = rec[0];
            memcpy(&p[1], &rec[1], 4);
            memcpy(&p[5], &rec[6], len);
            link_send(LINK_EVENT, p, 5 + len);
        }

        /* audio tap */
        while (spsc_used(&tap_q) >= 6 * AUDIO_BLOCK) {
            uint8_t blk[6 * AUDIO_BLOCK];
            spsc_read(&tap_q, blk, sizeof blk);
            link_send(LINK_TAP, blk, sizeof blk);
        }

        /* flow control credit: how far the modem has drained our DATA */
        uint32_t consumed = __atomic_load_n(&line.to_dc.tail, __ATOMIC_ACQUIRE);
        if (consumed != last_credit && time_reached(next_credit)) {
            uint8_t c[4];
            link_put_i32(c, (int32_t)consumed);
            link_send(LINK_CREDIT, c, 4);
            last_credit = consumed;
            next_credit = make_timeout_time_ms(20);
        }

        if (time_reached(next_status)) {
            next_status = make_timeout_time_ms(1000);
            send_status();
        }
    }
}
