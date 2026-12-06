/*
 * dcmodem - network MCU (ESP32-S3), two-chip build (Option B).
 *
 *   Wi-Fi STA  <->  lwIP (NAT)  <->  PPP server  <->  link (UART)  <->  RP2350 modem
 *
 * The RP2350 does everything that touches the phone line. This side waits for
 * a CONNECT event, answers the Dreamcast's PPP, and routes it to the internet.
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/stream_buffer.h"
#include "esp_system.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "driver/uart.h"
#include "link.h"
#include "netbridge.h"

static const char *TAG = "dcmodem";

#define LINK_UART_NUM ((uart_port_t)CONFIG_DCM_LINK_UART_NUM)

/* line_event_t values from the modem (lib/linectl.h) */
enum { LEV_OFFHOOK = 0, LEV_ONHOOK, LEV_DIGIT, LEV_DIALED, LEV_ANSWERING, LEV_CONNECT, LEV_NO_CARRIER, LEV_STATE };

/* PPP output waiting for link credit, in two queues. Small PPP frames (game
 * packets, TCP ACKs, DNS) go to the priority queue and are always sent first;
 * large frames (bulk downloads) wait in a small bulk queue. Without this a
 * download fills the buffer and game packets queue behind seconds of data. */
static StreamBufferHandle_t q_prio, q_bulk;
#define PRIO_MAX_FRAME 160
static uint8_t frame_buf[1600];
static int frame_len;
static SemaphoreHandle_t uart_tx_lock;
static volatile uint32_t sent_total, credit_total;
static volatile uint32_t drops;
static volatile uint32_t inflight_cap = CONFIG_DCM_INFLIGHT_CAP;   /* adjusted to the line rate at CONNECT */

/* ------------------------------------------------------------------ link */

static void link_send(uint8_t type, const uint8_t *p, size_t n)
{
    static uint8_t wire[LINK_MAX_WIRE];
    xSemaphoreTake(uart_tx_lock, portMAX_DELAY);
    size_t len = link_encode(type, p, n, wire);
    uart_write_bytes(LINK_UART_NUM, wire, len);
    xSemaphoreGive(uart_tx_lock);
}

static void link_set(uint8_t key, int32_t v)
{
    uint8_t p[5];
    p[0] = key;
    link_put_i32(&p[1], v);
    link_send(LINK_SET, p, 5);
}

/* PPP output (tcpip thread). Bytes are reassembled into whole PPP frames
 * (delimited by 0x7E flags) and queued by size. Never blocks: a frame that
 * does not fit is dropped (TCP retransmits; a stale game packet is useless). */
static void queue_frame(const uint8_t *f, size_t n)
{
    StreamBufferHandle_t q = n <= PRIO_MAX_FRAME ? q_prio : q_bulk;
    if (xStreamBufferSpacesAvailable(q) < n) { drops++; return; }
    xStreamBufferSend(q, f, n, 0);
}

static void to_dreamcast(void *user, const uint8_t *p, size_t n)
{
    (void)user;
    for (size_t i = 0; i < n; i++) {
        if (frame_len < (int)sizeof frame_buf) frame_buf[frame_len++] = p[i];
        if (p[i] == 0x7E && frame_len > 1) {          /* closing flag: frame complete */
            queue_frame(frame_buf, (size_t)frame_len);
            frame_len = 0;
            frame_buf[frame_len++] = 0x7E;            /* lwIP may omit the next opening flag */
        } else if (p[i] == 0x7E) {
            frame_len = 1;                            /* lone opening flag */
        }
    }
}

static void on_frame(void *user, uint8_t type, const uint8_t *p, size_t n)
{
    (void)user;
    switch (type) {
    case LINK_DATA:
        nb_input(p, n);
        break;
    case LINK_CREDIT:
        if (n >= 4) credit_total = (uint32_t)link_get_i32(p);
        break;
    case LINK_HELLO:
        ESP_LOGI(TAG, "modem: protocol %d, %.*s", n ? p[0] : -1, (int)(n > 1 ? n - 1 : 0), p + 1);
        sent_total = credit_total = 0;         /* modem rebooted: its counters restarted */
        xStreamBufferReset(q_prio);
        xStreamBufferReset(q_bulk);
        nb_call_ended();
        link_set(LINK_KEY_MAX_RATE, CONFIG_DCM_MAX_RATE);
        link_set(LINK_KEY_REGION, CONFIG_DCM_DIALTONE_REGION);
#ifdef CONFIG_DCM_V8_ENABLE
        link_set(LINK_KEY_V8_ENABLE, 1);
#else
        link_set(LINK_KEY_V8_ENABLE, 0);
#endif
        break;
    case LINK_EVENT: {
        if (n < 5) break;
        int ev = p[0];
        int32_t arg = link_get_i32(&p[1]);
        const char *txt = (const char *)&p[5];
        int tl = (int)(n - 5);
        switch (ev) {
        case LEV_OFFHOOK:    ESP_LOGI(TAG, "Dreamcast off-hook"); break;
        case LEV_DIALED:     ESP_LOGI(TAG, "dialled \"%.*s\"", tl, txt); break;
        case LEV_ANSWERING:  ESP_LOGI(TAG, "answering"); break;
        case LEV_CONNECT:
            ESP_LOGI(TAG, "CONNECT %ld %.*s", (long)arg, tl, txt);
            /* allow about CONFIG_DCM_INFLIGHT_MS of line time in flight: enough to keep
             * the line busy, little enough that game packets do not wait behind it */
            {
                uint32_t cap = (uint32_t)arg / 10 * CONFIG_DCM_INFLIGHT_MS / 1000;
                inflight_cap = cap < 64 ? 64 : (cap > CONFIG_DCM_INFLIGHT_CAP ? CONFIG_DCM_INFLIGHT_CAP : cap);
            }
            xStreamBufferReset(q_prio);
            xStreamBufferReset(q_bulk);
            frame_len = 0;
            nb_call_connected();
            break;
        case LEV_NO_CARRIER: ESP_LOGI(TAG, "NO CARRIER"); nb_call_ended(); break;
        case LEV_ONHOOK:     ESP_LOGI(TAG, "Dreamcast on-hook"); nb_call_ended(); break;
        case LEV_STATE:      ESP_LOGD(TAG, "line %.*s", tl, txt); break;
        default: break;
        }
        break;
    }
    case LINK_STATUS:
        if (n >= 11)
            ESP_LOGD(TAG, "status: state %d rate %d overruns %ld fifo free %ld ppp %s drops %lu",
                     p[0], p[1] | (p[2] << 8), (long)link_get_i32(&p[3]), (long)link_get_i32(&p[7]),
                     nb_ppp_up() ? "up" : "down", (unsigned long)drops);
        break;
    case LINK_LOG:
        ESP_LOGI(TAG, "modem: %.*s", (int)n, p);
        break;
    default:
        break;
    }
}

static void link_rx_task(void *arg)
{
    (void)arg;
    static link_dec_t dec;
    link_dec_init(&dec);
    uint8_t buf[256];
    for (;;) {
        int k = uart_read_bytes(LINK_UART_NUM, buf, sizeof buf, pdMS_TO_TICKS(10));
        if (k > 0) link_dec_feed(&dec, buf, (size_t)k, on_frame, NULL);
    }
}

/* Sends PPP output to the modem, never more than inflight_cap bytes ahead of
 * what the modem has actually transmitted (about 150 ms of line time). */
static void link_tx_task(void *arg)
{
    (void)arg;
    uint8_t buf[200];
    for (;;) {
        uint32_t inflight = sent_total - credit_total;
        if (inflight >= inflight_cap) { vTaskDelay(pdMS_TO_TICKS(5)); continue; }
        size_t room = inflight_cap - inflight;
        if (room > sizeof buf) room = sizeof buf;
        size_t k = xStreamBufferReceive(q_prio, buf, room, 0);          /* priority first */
        if (!k) k = xStreamBufferReceive(q_bulk, buf, room, pdMS_TO_TICKS(5));
        if (k) {
            link_send(LINK_DATA, buf, k);
            sent_total += (uint32_t)k;
        }
    }
}

/* ------------------------------------------------------------------ Wi-Fi */

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED)) {
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "Wi-Fi up, IP " IPSTR, IP2STR(&e->ip_info.ip));
    }
}

static void wifi_init(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wc));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL));
    wifi_config_t c = { 0 };
    strncpy((char *)c.sta.ssid, CONFIG_DCM_WIFI_SSID, sizeof c.sta.ssid);
    strncpy((char *)c.sta.password, CONFIG_DCM_WIFI_PASSWORD, sizeof c.sta.password);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &c));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);          /* power save adds tens of ms of latency */
}

/* ------------------------------------------------------------------ main */

void app_main(void)
{
    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    uart_config_t uc = {
        .baud_rate = CONFIG_DCM_LINK_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(LINK_UART_NUM, 4096, 4096, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(LINK_UART_NUM, &uc));
    ESP_ERROR_CHECK(uart_set_pin(LINK_UART_NUM, CONFIG_DCM_LINK_TX_PIN, CONFIG_DCM_LINK_RX_PIN,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));

    q_prio = xStreamBufferCreate(1024, 1);
    q_bulk = xStreamBufferCreate(CONFIG_DCM_TX_BUFFER, 1);
    uart_tx_lock = xSemaphoreCreateMutex();

    wifi_init();

    nb_config_t nc = {
        .local_ip = CONFIG_DCM_PPP_LOCAL_IP,
        .remote_ip = CONFIG_DCM_PPP_REMOTE_IP,
        .dns = CONFIG_DCM_DNS_SERVER,
        .dns2 = CONFIG_DCM_DNS_SERVER2,
#ifdef CONFIG_DCM_PPP_REQUIRE_PAP
        .pap_user = CONFIG_DCM_PPP_USER,
        .pap_password = CONFIG_DCM_PPP_PASSWORD,
#endif
        .send = to_dreamcast,
    };
    nb_init(&nc);

    xTaskCreatePinnedToCore(link_rx_task, "link_rx", 4096, NULL, 10, NULL, 1);
    xTaskCreatePinnedToCore(link_tx_task, "link_tx", 4096, NULL, 10, NULL, 1);

    uint8_t q = 0;
    link_send(LINK_GET_STATUS, &q, 0);
    ESP_LOGI(TAG, "ready");
}
