/*
 * dcmodem, USB modem build: an RP2350 that a computer (DreamPi) or DC-PicoLink's ESP32 sees as
 * a USB voice modem, and that talks to the Dreamcast's built-in modem itself through a few
 * resistors and capacitors: PWM out, the RP2350's own ADC in, no codec, no hybrid.
 *
 * core 0: real time, no interrupts. Every 5 ms: 2400 ADC samples (480 kHz) -> 40 line samples
 *         (8 kHz) -> line controller (DTMF/pulse digits, answer, V.32bis/V.22bis) -> 40 samples
 *         -> 1200 PWM values (240 kHz). ADC and PWM run from endless DMA rings; both rates come
 *         from the same crystal, so they never drift apart.
 * core 1: USB (TinyUSB, its interrupts are on this core) and the AT command layer.
 *
 * ATI1 shows the line state and measurements, ATI2 the last line events.
 */
#include <string.h>
#include <stdio.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/clocks.h"
#include "hardware/pwm.h"
#include "hardware/adc.h"
#include "hardware/dma.h"
#include "hardware/regs/dma.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "tusb.h"
#include "device/usbd_pvt.h"
#include "board.h"
#include "linectl.h"
#include "atmodem.h"
#include "pwmfe.h"
#include "spsc.h"

#define FW_ID "dcmodem-usb 1"
#define BLK 40                                         /* 5 ms at 8 kHz */
#define DMA_ENDLESS ((DMA_CH0_TRANS_COUNT_MODE_VALUE_ENDLESS << DMA_CH0_TRANS_COUNT_MODE_LSB) | 1u)

#define ADC_RING_BITS 13                               /* 8192 samples = 17 ms */
#define ADC_RING (1u << ADC_RING_BITS)
#define PWM_RING_BITS 13                               /* 8192 values = 34 ms */
#define PWM_RING (1u << PWM_RING_BITS)
#define PWM_LEAD (BLK * PWMFE_OSR * 3 / 2)             /* PWM values written ahead of the DMA: 7.5 ms */

static uint16_t adc_ring[ADC_RING] __attribute__((aligned(ADC_RING * 2)));
static uint16_t pwm_ring[PWM_RING] __attribute__((aligned(PWM_RING * 2)));
static int adc_dma, pwm_dma;

static line_t line;
static pwm_mod_t pmod;
static adc_dec_t adec;

/* core 0 -> core 1: line events (u8 ev, i32 arg, u8 len, text) */
static spsc_t ev_q;
static uint8_t ev_buf[2048];

/* measurements, written by core 0, read by core 1 for ATI1 */
static volatile uint32_t m_blocks, m_load_us, m_load_max_us, m_adc_peak, m_adc_peak_hold, m_resync;

/* ---------------------------------------------------------------- core 0 */

static void on_line_event(void *user, line_event_t ev, int arg, const char *str)
{
    (void)user;
    size_t len = str ? strlen(str) : 0;
    if (len > 40) len = 40;
    if (spsc_free(&ev_q) < 6 + len) return;            /* drop rather than block the DSP */
    uint8_t rec[6] = { (uint8_t)ev, (uint8_t)arg, (uint8_t)(arg >> 8), (uint8_t)(arg >> 16), (uint8_t)(arg >> 24), (uint8_t)len };
    spsc_write(&ev_q, rec, 6);
    if (len) spsc_write(&ev_q, (const uint8_t *)str, len);
}

static void line_feed(void *user, bool on)
{
    (void)user;
#if PIN_LINE_FEED >= 0
    gpio_put(PIN_LINE_FEED, on);
#else
    (void)on;
#endif
}

static uint32_t adc_wr_index(void)
{
    return (uint32_t)((dma_channel_hw_addr((uint)adc_dma)->write_addr - (uintptr_t)adc_ring) >> 1) & (ADC_RING - 1);
}

static uint32_t pwm_rd_index(void)
{
    return (uint32_t)((dma_channel_hw_addr((uint)pwm_dma)->read_addr - (uintptr_t)pwm_ring) >> 1) & (PWM_RING - 1);
}

static void frontend_start(void)
{
    /* PWM: 150 MHz / 625 = 240 kHz, channel on PIN_PWM_OUT, compare values from the ring */
    for (uint32_t i = 0; i < PWM_RING; i++) pwm_ring[i] = PWMFE_TOP / 2;
    uint slice = pwm_gpio_to_slice_num(PIN_PWM_OUT);
    pwm_config pc = pwm_get_default_config();
    pwm_config_set_clkdiv_int(&pc, 1);
    pwm_config_set_wrap(&pc, PWMFE_TOP - 1);
    pwm_init(slice, &pc, false);
    pwm_set_gpio_level(PIN_PWM_OUT, PWMFE_TOP / 2);
    gpio_set_function(PIN_PWM_OUT, GPIO_FUNC_PWM);
    /* the 16-bit write lands in both halves of CC: the other channel of the slice is unused */
    pwm_dma = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config((uint)pwm_dma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_ring(&c, false, PWM_RING_BITS + 1);
    channel_config_set_dreq(&c, pwm_get_dreq(slice));
    dma_channel_configure((uint)pwm_dma, &c, &pwm_hw->slice[slice].cc, pwm_ring, DMA_ENDLESS, true);
    pwm_set_enabled(slice, true);

    /* ADC: 48 MHz / 100 = 480 kHz on PIN_ADC_IN, into the ring */
    adc_init();
    adc_gpio_init(PIN_ADC_IN);
    adc_select_input(PIN_ADC_IN - 26);
    adc_fifo_setup(true, true, 1, false, false);
    adc_set_clkdiv(99.0f);
    adc_dma = dma_claim_unused_channel(true);
    c = dma_channel_get_default_config((uint)adc_dma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_ring(&c, true, ADC_RING_BITS + 1);
    channel_config_set_dreq(&c, DREQ_ADC);
    dma_channel_configure((uint)adc_dma, &c, adc_ring, &adc_hw->fifo, DMA_ENDLESS, true);
    adc_run(true);
}

static void core0_loop(void)
{
    static int16_t rx[BLK], tx[BLK];
    static uint16_t pv[BLK * PWMFE_OSR];
    const uint32_t need = BLK * ADCFE_OSR;              /* 2400 */
    uint32_t adc_rd = adc_wr_index();
    uint32_t pwm_wr = (pwm_rd_index() + PWM_LEAD) & (PWM_RING - 1);
    watchdog_enable(500, true);
    for (;;) {
        uint32_t avail;
        while ((avail = (adc_wr_index() - adc_rd) & (ADC_RING - 1)) < need) tight_loop_contents();
        uint32_t t0 = time_us_32();
#if PIN_DSP_LOAD >= 0
        gpio_put(PIN_DSP_LOAD, 1);
#endif
        if (avail > ADC_RING - need) {                  /* fell behind by most of the ring */
            adc_rd = (adc_wr_index() - need) & (ADC_RING - 1);
            m_resync++;
        }
        /* ADC -> 8 kHz (the ring may wrap inside the block) */
        uint32_t first = ADC_RING - adc_rd;
        int n = 0;
        if (first >= need) n = adc_dec_block(&adec, &adc_ring[adc_rd], (int)need, rx);
        else {
            n = adc_dec_block(&adec, &adc_ring[adc_rd], (int)first, rx);
            n += adc_dec_block(&adec, adc_ring, (int)(need - first), rx + n);
        }
        uint32_t pk = 0;
        for (uint32_t i = 0; i < need; i += 8) {
            int d = (int)(adc_ring[(adc_rd + i) & (ADC_RING - 1)] & 0xFFF) - 2048;
            uint32_t a = (uint32_t)(d < 0 ? -d : d);
            if (a > pk) pk = a;
        }
        m_adc_peak = pk;
        if (pk > m_adc_peak_hold) m_adc_peak_hold = pk;
        adc_rd = (adc_rd + need) & (ADC_RING - 1);
        (void)n;

        bool raw = gpio_get(PIN_HOOK);
        bool offhook = PIN_HOOK_ACTIVE_LOW ? !raw : raw;
        line_process(&line, rx, tx, BLK, offhook);

        /* 8 kHz -> PWM values, ahead of the PWM DMA */
        pwm_mod_block(&pmod, tx, BLK, pv);
        uint32_t lead = (pwm_wr - pwm_rd_index()) & (PWM_RING - 1);
        if (lead < BLK * PWMFE_OSR / 4 || lead > PWM_RING - BLK * PWMFE_OSR) {
            pwm_wr = (pwm_rd_index() + PWM_LEAD) & (PWM_RING - 1);   /* drifted: start again */
            m_resync++;
        }
        for (uint32_t i = 0; i < BLK * PWMFE_OSR; i++) pwm_ring[(pwm_wr + i) & (PWM_RING - 1)] = pv[i];
        pwm_wr = (pwm_wr + BLK * PWMFE_OSR) & (PWM_RING - 1);

#if PIN_DSP_LOAD >= 0
        gpio_put(PIN_DSP_LOAD, 0);
#endif
        uint32_t dt = time_us_32() - t0;
        m_load_us = dt;
        if (dt > m_load_max_us) m_load_max_us = dt;
        m_blocks++;
        watchdog_update();
    }
}

/* ---------------------------------------------------------------- core 1 */

static atm_t at;
static volatile bool dcd_want, dcd_sent, state_dirty = true;
uint8_t usb_notif_ep(void);

static void usb_write(void *u, const uint8_t *p, size_t n)
{
    (void)u;
    if (!tud_cdc_connected()) return;                   /* nobody has the port open */
    absolute_time_t until = make_timeout_time_ms(50);
    while (n) {
        uint32_t k = tud_cdc_write(p, (uint32_t)n);
        p += k; n -= k;
        if (!n) break;
        tud_cdc_write_flush();
        tud_task();
        if (time_reached(until)) break;                 /* the host stopped reading: drop */
    }
}

static size_t usb_room(void *u) { (void)u; return tud_cdc_connected() ? tud_cdc_write_available() : 0; }

static void usb_dcd(void *u, bool on) { (void)u; dcd_want = on; state_dirty = true; }

/* CDC SERIAL_STATE notification: DCD (bit 0) and DSR (bit 1). pppd waits for DCD. */
static void send_serial_state(void)
{
    static uint8_t msg[10] __attribute__((aligned(4)));
    uint8_t ep = usb_notif_ep();
    if (!state_dirty || !tud_mounted() || usbd_edpt_busy(0, ep)) return;
    bool d = dcd_want;
    msg[0] = 0xA1; msg[1] = 0x20;                       /* class, interface; SERIAL_STATE */
    msg[2] = 0; msg[3] = 0; msg[4] = 0; msg[5] = 0;     /* wValue, wIndex = interface 0 */
    msg[6] = 2; msg[7] = 0;                             /* wLength */
    msg[8] = (uint8_t)((d ? 1 : 0) | 2); msg[9] = 0;
    if (!usbd_edpt_claim(0, ep)) return;
    if (!usbd_edpt_xfer(0, ep, msg, sizeof msg)) { usbd_edpt_release(0, ep); return; }
    dcd_sent = d;
    state_dirty = dcd_want != d;
}

/* ---- the last line events, for ATI2 ---- */
#define LOGN 16
static char logl[LOGN][64];
static int logi;

static void log_event(line_event_t ev, int arg, const char *str)
{
    char *l = logl[logi++ % LOGN];
    uint32_t ms = to_ms_since_boot(get_absolute_time());
    switch (ev) {
    case LEV_STATE:      snprintf(l, 64, "%lu.%03lu %s", ms / 1000, ms % 1000, str); break;
    case LEV_DIGIT:      snprintf(l, 64, "%lu.%03lu digit %c", ms / 1000, ms % 1000, arg); break;
    case LEV_CONNECT:    snprintf(l, 64, "%lu.%03lu CONNECT %d %s", ms / 1000, ms % 1000, arg, str); break;
    case LEV_NO_CARRIER: snprintf(l, 64, "%lu.%03lu NO CARRIER", ms / 1000, ms % 1000); break;
    case LEV_OFFHOOK:    snprintf(l, 64, "%lu.%03lu Dreamcast off-hook", ms / 1000, ms % 1000); break;
    case LEV_ONHOOK:     snprintf(l, 64, "%lu.%03lu Dreamcast on-hook", ms / 1000, ms % 1000); break;
    default:             logi--; break;
    }
}

static const char *usb_info(void *u, int n)
{
    (void)u;
    static char t[900];
    int k = 0;
    if (n == 1) {
        k += snprintf(t + k, sizeof t - k, "%s\r\nline %s, rate %d\r\n", FW_ID, line_state_name(line.state), line_rate(&line));
        k += snprintf(t + k, sizeof t - k, "DSP %lu us per 5 ms block (max %lu)\r\n", m_load_us, m_load_max_us);
        k += snprintf(t + k, sizeof t - k, "ADC peak %lu counts now, %lu max (of 2047)\r\n", m_adc_peak, m_adc_peak_hold);
        k += snprintf(t + k, sizeof t - k, "echo delay %d, V.32 training MSE %.4f, resyncs %lu, overruns %lu\r\n",
                      line.v32.ec_delay_measured, (double)line.v32.train_mse, m_resync, line.overruns);
        m_load_max_us = 0;
        m_adc_peak_hold = 0;
    } else if (n == 2) {
        for (int i = 0; i < LOGN; i++) {
            const char *l = logl[(logi + i) % LOGN];
            if (l[0]) k += snprintf(t + k, sizeof t - k, "%s\r\n", l);
        }
        if (!k) k += snprintf(t + k, sizeof t - k, "no events yet\r\n");
    } else return NULL;
    return t;
}

/* ---- status LED ---- */
static void led_put(uint32_t grb)
{
#ifdef PIN_LED_WS2812
    uint32_t c = clock_get_hz(clk_sys) / 1000000u;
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
#elif defined(PIN_LED)
    gpio_put(PIN_LED, grb != 0);
#else
    (void)grb;
#endif
}

/* dim blue: waiting; amber: Dreamcast off-hook / training; green: connected; white flash: USB not open */
static void led_task(void)
{
    static uint32_t shown = 0xFFFFFFFFu;
    static absolute_time_t next;
    if (!time_reached(next)) return;
    next = make_timeout_time_ms(20);
    uint32_t grb;
    switch (line.state) {
    case LINE_ONHOOK:       grb = tud_cdc_connected() ? 0x000004 : 0x040404; break;
    case LINE_DATA:         grb = 0x200000; break;
    case LINE_DISCONNECTED: grb = 0x000000; break;
    default:                grb = 0x0C1800; break;
    }
    if (grb != shown) { led_put(grb); shown = grb; }
}

static void core1_main(void)
{
#ifdef PIN_LED_WS2812
    gpio_init(PIN_LED_WS2812);
    gpio_set_dir(PIN_LED_WS2812, GPIO_OUT);
#elif defined(PIN_LED)
    gpio_init(PIN_LED);
    gpio_set_dir(PIN_LED, GPIO_OUT);
#endif
    atm_io_t io = { .write = usb_write, .set_dcd = usb_dcd, .room = usb_room, .info = usb_info };
    atm_init(&at, &line, &io, "RP2350 soft modem (V.32bis, V.22bis)");
    tusb_init();

    static uint8_t pend[256];
    uint32_t pn = 0, po = 0;
    bool dtr = false;
    atm_set_dtr(&at, false);
    for (;;) {
        tud_task();
        uint32_t now = to_ms_since_boot(get_absolute_time());
        bool d = tud_cdc_connected();
        if (d != dtr) { dtr = d; atm_set_dtr(&at, d); state_dirty = true; }
        /* from the host: what the AT layer cannot take yet stays here (USB flow control) */
        if (pn == 0 && tud_cdc_available()) { pn = tud_cdc_read(pend, sizeof pend); po = 0; }
        if (pn) {
            size_t k = atm_host_input(&at, pend + po, pn, now);
            po += (uint32_t)k; pn -= (uint32_t)k;
        }
        /* line events from core 0 */
        while (spsc_used(&ev_q) >= 6) {
            uint8_t r[6];
            char s[41];
            spsc_read(&ev_q, r, 6);
            int arg = (int)((uint32_t)r[1] | ((uint32_t)r[2] << 8) | ((uint32_t)r[3] << 16) | ((uint32_t)r[4] << 24));
            size_t len = r[5];
            spsc_read(&ev_q, (uint8_t *)s, len);
            s[len] = 0;
            log_event((line_event_t)r[0], arg, s);
            atm_line_event(&at, (line_event_t)r[0], arg, s);
        }
        atm_poll(&at, now);
        tud_cdc_write_flush();
        send_serial_state();
        led_task();
    }
}

/* ---------------------------------------------------------------- start */

int main(void)
{
    /* the PWM and ADC rates (lib/pwmfe.h) assume 150 MHz */
    if (clock_get_hz(clk_sys) != 150000000u) set_sys_clock_khz(150000, true);

    gpio_init(PIN_HOOK);
    gpio_set_dir(PIN_HOOK, GPIO_IN);
    gpio_pull_up(PIN_HOOK);
#if PIN_LINE_FEED >= 0
    gpio_init(PIN_LINE_FEED);
    gpio_set_dir(PIN_LINE_FEED, GPIO_OUT);
    gpio_put(PIN_LINE_FEED, 1);
#endif
#if PIN_DSP_LOAD >= 0
    gpio_init(PIN_DSP_LOAD);
    gpio_set_dir(PIN_DSP_LOAD, GPIO_OUT);
#endif

    spsc_init(&ev_q, ev_buf, sizeof ev_buf);
    line_config_t cfg;
    line_config_defaults(&cfg);
    cfg.host_control = true;
    cfg.tx_dbfs = -6.0f;                                /* about -14 dBm on the line with the RC stages */
    cfg.event = on_line_event;
    cfg.line_feed = line_feed;
    line_init(&line, &cfg);
    pwm_mod_init(&pmod, 0.95f);
    adc_dec_init(&adec, 16.0f);

    multicore_launch_core1(core1_main);
    frontend_start();
    core0_loop();
}
