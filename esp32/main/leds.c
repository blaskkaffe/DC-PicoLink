/*
 * The LEDs (../../firmware/leds_model.h has the colours and patterns): the box works out the state,
 * draws it on its own RGB LED (WS2812, CONFIG_DCL_LED_GPIO; the ESP32-S3 SuperMini's is on GPIO48,
 * sent by the RMT) and sends it to the cable with its clock, so the cable's LED shows the same in step.
 * The cable sends its SD activity back, so both flicker white while the Dreamcast uses the card.
 */
#include <string.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "app.h"
#include "leds_model.h"
#include "link_model.h"
#if CONFIG_DCL_LED_GPIO >= 0
#include "driver/rmt_tx.h"
static rmt_channel_handle_t ch;
static rmt_encoder_handle_t enc;
static bool have_led;

static void put(uint32_t rgb) {
    if (!have_led) return;
    uint32_t g = led_grb(rgb);
    static uint8_t b[3];                          /* read by the RMT while it sends: not on the stack */
    b[0] = (uint8_t)(g >> 16); b[1] = (uint8_t)(g >> 8); b[2] = (uint8_t)g;
    rmt_transmit_config_t tc = { .loop_count = 0 };
    if (rmt_transmit(ch, enc, b, sizeof b, &tc) == ESP_OK) rmt_tx_wait_all_done(ch, 10);
}
static void led_hw_init(void) {
    rmt_tx_channel_config_t c = {
        .gpio_num = CONFIG_DCL_LED_GPIO, .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10000000,                /* 0.1 us ticks */
        .mem_block_symbols = 48, .trans_queue_depth = 2,
    };
    if (rmt_new_tx_channel(&c, &ch) != ESP_OK) { ESP_LOGW("leds", "no RMT channel for the LED"); return; }
    rmt_bytes_encoder_config_t bc = {             /* WS2812: 0 = 0.3 us high, 0.9 low; 1 = 0.9 high, 0.3 low */
        .bit0 = { .level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9 },
        .bit1 = { .level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3 },
        .flags.msb_first = 1,
    };
    if (rmt_new_bytes_encoder(&bc, &enc) != ESP_OK || rmt_enable(ch) != ESP_OK) { ESP_LOGW("leds", "LED encoder failed"); return; }
    have_led = true;
}
#else
static void put(uint32_t rgb) { (void)rgb; }
static void led_hw_init(void) {}
#endif

volatile uint32_t leds_dc_data;
static volatile uint32_t sd_count;                /* the cable's SD activity (LINK_CH_LED) */
static volatile int64_t update_mark_us = -10000000;

void leds_update_mark(void) { update_mark_us = esp_timer_get_time(); }
static volatile int64_t sd_seen_us;          /* the Dreamcast last used the slot card (traffic log: when the box may write it) */
void leds_from_cable(const uint8_t *p, size_t n) {
    uint32_t c;
    if (!led_unpack_sd(p, n, &c)) return;
    if (c != sd_count) sd_seen_us = esp_timer_get_time();
    sd_count = c;
}
int64_t dc_sd_seen_us(void) { return sd_seen_us; }

/* Fault 2 (no link to the cable) only on a box that has had a cable: the ESP32 alone (USB modem,
   BBA socket) has none and must not blink red for it. Remembered in NVS from the first link. */
static bool cable_seen;
static void note_cable(void) {
    if (cable_seen || !link_is_up()) return;
    cable_seen = true;
    nvs_handle_t h;
    if (nvs_open("dcl", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "cable_seen", 1); nvs_commit(h); nvs_close(h); }
}

static void task(void *arg) {
    (void)arg;
    { uint8_t v = 0; nvs_handle_t h; if (nvs_open("dcl", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "cable_seen", &v); nvs_close(h); } cable_seen = v != 0; }
    led_act_t act = { 0 }, sda = { 0 };
    uint32_t shown = 0xFFFFFFFFu, sent_ms = 0;
    led_state_t sent = { 0xFF, 0xFF, 0xFF, 0xFF };
    for (;;) {
        int64_t us = esp_timer_get_time();
        uint32_t now = (uint32_t)(us / 1000);
        bool setting_up = false;
        int p = ppp_led_way(&setting_up);
        int way = p == 1 ? LED_WAY_SERIAL : p == 2 ? LED_WAY_MODEM
                : dc_eth_is_active() ? LED_WAY_W5500 : wired_dc_active() ? LED_WAY_BBA : LED_WAY_NONE;
        /* the service: a call, or the program on Ethernet, says where it went (DCNet or this box); idle
           shows the network switch on the page */
        bool dcnet = p ? dcnet_active() : way == LED_WAY_W5500 ? dcnet_eth_on(1) : way == LED_WAY_BBA ? dcnet_eth_on(2) : dcnet_selected();
        bool updating = us - update_mark_us < 3000000;
        note_cable();
        led_state_t s = led_box_state(now, updating, inet_up(), link_is_up() || !cable_seen, way, setting_up, dcnet);
        /* to the cable: when it changes, and every second (its copy goes stale after LED_FRESH_MS) */
        if (link_is_up() && (memcmp(&s, &sent, sizeof s) || now - sent_ms >= 1000u)) {
            uint8_t m[9];
            if (link_send(LINK_CH_LED, m, led_pack(m, &s, now))) { sent = s; sent_ms = now; }
        }
        bool dip = led_act_dark(&act, leds_dc_data + ppp_frames_in(), now);
        bool flick = led_act_dark(&sda, sd_count, now);
        uint32_t want = led_render(&s, now, dip, flick);
        if (want != shown) { put(want); shown = want; }   /* >= 50 us between frames: the WS2812's reset */
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void leds_start(void) {
    led_hw_init();
    xTaskCreate(task, "leds", 2560, NULL, 2, NULL);
}
