/*
 * The board's RGB LED (WS2812, CONFIG_DCL_LED_GPIO; the ESP32-S3 SuperMini's is on GPIO48): how the
 * Dreamcast is connected, in the colours of ../../firmware/leds_model.h (the cable's LED uses the same):
 * blue a serial call, yellow a USB modem call, cyan the cable's W5500, white the BBA socket; a short
 * dark blink when its data passes; green = ready, red flash = no Internet. Sent by the RMT (24 bits).
 */
#include "sdkconfig.h"
#include "app.h"
#include "leds_model.h"
#if CONFIG_DCL_LED_GPIO >= 0
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/rmt_tx.h"

volatile uint32_t leds_dc_data;
static rmt_channel_handle_t ch;
static rmt_encoder_handle_t enc;

static void put(uint32_t rgb) {
    uint32_t g = led_grb(rgb);
    static uint8_t b[3];                          /* read by the RMT while it sends: not on the stack */
    b[0] = (uint8_t)(g >> 16); b[1] = (uint8_t)(g >> 8); b[2] = (uint8_t)g;
    rmt_transmit_config_t tc = { .loop_count = 0 };
    if (rmt_transmit(ch, enc, b, sizeof b, &tc) == ESP_OK) rmt_tx_wait_all_done(ch, 10);
}

static void task(void *arg) {
    (void)arg;
    led_act_t act = { 0 };
    uint32_t shown = 0xFFFFFFFFu;
    for (;;) {
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        bool setting_up = false;
        int p = ppp_led_way(&setting_up);
        int way = p == 1 ? LED_WAY_SERIAL : p == 2 ? LED_WAY_MODEM
                : dc_eth_is_active() ? LED_WAY_W5500 : wired_dc_active() ? LED_WAY_BBA : LED_WAY_NONE;
        bool dark = led_act_dark(&act, leds_dc_data + ppp_frames_in(), now);
        /* the service: a call says where it went (DCNet or this box); the cable's network and the BBA
           socket always use this box; idle shows the network switch on the page */
        bool dcnet = p ? dcnet_active() : way == LED_WAY_NONE && dcnet_selected();
        uint32_t want = led_box(inet_up(), link_is_up(), way, setting_up, dcnet, dark, now);
        if (want != shown) { put(want); shown = want; }   /* >= 50 us between frames: the WS2812's reset */
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void leds_start(void) {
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
    xTaskCreate(task, "leds", 2048, NULL, 2, NULL);
}
#else
volatile uint32_t leds_dc_data;
void leds_start(void) {}
#endif
