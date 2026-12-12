/*
 * A USB Ethernet adapter on the ESP32's USB socket (owner, 2026-12-12): the wired port's other
 * hardware next to the W5500 module (wired.c: each port the uplink to the router or the socket for
 * the Dreamcast's broadband adapter, both at once).
 *
 * The class is CDC-ECM: one Ethernet frame per bulk transfer each way, a short packet (or a zero
 * length one) ends it, and a notification on the interrupt endpoint says whether a cable is in.
 * Adapters with Realtek's RTL8152/8153 come up in their own vendor mode; their second
 * configuration is ECM, and the USB host picks it when they are plugged in (usbport.c's
 * enumeration filter). ASIX AX88179/AX88772 adapters have no ECM mode: they are named in the log
 * and not used. NCM (some newer adapters, phones) is not done yet.
 *
 * usbport.c's client opens the device; this task sets it up and takes it down; the transfers'
 * callbacks run in usbport.c's client task.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "sdkconfig.h"
#include "app.h"

#if CONFIG_DCL_USB_MODEM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"
#include "usb/usb_host.h"

void wired_usb_attach(const uint8_t mac[6], bool on);
void wired_usb_link(bool on);
void wired_usb_frame(uint8_t *buf, uint32_t len);
bool wired_usb_wanted(void);
usb_host_client_handle_t usbport_client(void);

#define RX_N    2
#define TX_N    4
#define FRAME   1536u                     /* a multiple of 64 and of 512, over 1514 */

static QueueHandle_t q;                   /* device addresses offered by usbport.c */
static QueueHandle_t fq;                  /* frames in, from the callbacks to this task (lwIP's input runs here, not in usbport.c's client task) */
typedef struct { uint8_t *b; uint32_t n; } fr_t;
static usb_device_handle_t dev;
static volatile bool gone;
static uint8_t comm_itf, data_itf, data_alt, ep_in, ep_out, ep_int, mac_idx;
static uint16_t mps_out, mps_int;
static usb_transfer_t *rx[RX_N], *tx[TX_N], *ntf, *ctl;
static volatile bool tx_busy[TX_N], rx_busy[RX_N], ntf_busy;
static SemaphoreHandle_t ctl_done;
static portMUX_TYPE txmx = portMUX_INITIALIZER_UNLOCKED;
static struct { uint32_t rx, tx, tx_full, rx_err; } cnt;

#include "usbeth_model.h"

/* usbport.c: is this device an ECM adapter? (its active configuration) */
bool usbeth_is_ecm(const usb_config_desc_t *cd) { ecm_t e; return cd && ecm_find((const uint8_t *)cd, cd->wTotalLength, &e); }
void usbeth_offer(uint8_t addr) { if (q) xQueueSend(q, &addr, 0); }
void usbeth_gone(usb_device_handle_t d) { if (dev && d == dev) gone = true; }

bool usbeth_ecm_config(uint16_t vid, uint16_t pid, uint8_t nconf, uint8_t *cfg) { return ecm_config_for(vid, pid, nconf, cfg); }

/* ---- control requests (this task waits; usbport.c's client task runs the callback) ---- */
static void ctl_cb(usb_transfer_t *t) { (void)t; xSemaphoreGive(ctl_done); }
static int control(uint8_t type, uint8_t req, uint16_t val, uint16_t idx, uint16_t len, uint8_t *data) {
    usb_setup_packet_t *s = (usb_setup_packet_t *)ctl->data_buffer;
    s->bmRequestType = type; s->bRequest = req; s->wValue = val; s->wIndex = idx; s->wLength = len;
    if (!(type & 0x80) && len) memcpy(ctl->data_buffer + 8, data, len);
    ctl->num_bytes = 8 + len;
    ctl->device_handle = dev; ctl->bEndpointAddress = 0; ctl->callback = ctl_cb; ctl->timeout_ms = 1000;
    xSemaphoreTake(ctl_done, 0);
    if (usb_host_transfer_submit_control(usbport_client(), ctl) != ESP_OK) return -1;
    if (xSemaphoreTake(ctl_done, pdMS_TO_TICKS(1500)) != pdTRUE) return -1;
    if (ctl->status != USB_TRANSFER_STATUS_COMPLETED) return -1;
    int got = ctl->actual_num_bytes - 8;
    if ((type & 0x80) && got > 0 && data) memcpy(data, ctl->data_buffer + 8, (size_t)got);
    return got < 0 ? 0 : got;
}

static bool read_mac(uint8_t mac[6]) {
    uint8_t b[64];
    int k = control(0x80, 0x06, (uint16_t)(0x0300 | mac_idx), 0x0409, sizeof b, b);
    return k > 0 && ecm_mac_parse(b, (size_t)k, mac);
}

/* ---- frames ---- */
static void rx_cb(usb_transfer_t *t) {
    int i = (int)(intptr_t)t->context;
    if (t->status == USB_TRANSFER_STATUS_COMPLETED && t->actual_num_bytes >= 14 && t->actual_num_bytes <= 1514) {
        uint8_t *b = malloc((size_t)t->actual_num_bytes);
        if (b) {
            memcpy(b, t->data_buffer, (size_t)t->actual_num_bytes);
            fr_t f = { b, (uint32_t)t->actual_num_bytes };
            if (xQueueSend(fq, &f, 0) == pdTRUE) cnt.rx++; else { free(b); cnt.rx_err++; }
        }
    } else if (t->status != USB_TRANSFER_STATUS_COMPLETED) cnt.rx_err++;
    if (gone || (t->status != USB_TRANSFER_STATUS_COMPLETED && t->status != USB_TRANSFER_STATUS_TIMED_OUT)) { rx_busy[i] = false; return; }
    if (usb_host_transfer_submit(t) != ESP_OK) rx_busy[i] = false;
}

static void tx_cb(usb_transfer_t *t) { tx_busy[(int)(intptr_t)t->context] = false; }

/* wired.c: one frame out (lwIP's thread); false = no free transfer, the frame is dropped */
bool usbeth_tx(const uint8_t *f, size_t n) {
    if (!dev || gone || n > FRAME) return false;
    int i = -1;
    taskENTER_CRITICAL(&txmx);
    for (int k = 0; k < TX_N; k++) if (!tx_busy[k]) { tx_busy[k] = true; i = k; break; }
    taskEXIT_CRITICAL(&txmx);
    if (i < 0) { cnt.tx_full++; return false; }
    usb_transfer_t *t = tx[i];
    memcpy(t->data_buffer, f, n);
    t->num_bytes = (int)n;
    t->flags = (mps_out && n % mps_out == 0) ? USB_TRANSFER_FLAG_ZERO_PACK : 0;   /* the frame ends with a zero-length packet */
    if (usb_host_transfer_submit(t) != ESP_OK) { tx_busy[i] = false; return false; }
    cnt.tx++;
    return true;
}

/* the interrupt endpoint: NETWORK_CONNECTION (0x00): wValue 1 = a cable is in */
static void ntf_cb(usb_transfer_t *t) {
    if (t->status == USB_TRANSFER_STATUS_COMPLETED && t->actual_num_bytes >= 8 && t->data_buffer[0] == 0xA1 && t->data_buffer[1] == 0x00)
        wired_usb_link((t->data_buffer[2] | t->data_buffer[3] << 8) != 0);
    if (gone || (t->status != USB_TRANSFER_STATUS_COMPLETED && t->status != USB_TRANSFER_STATUS_TIMED_OUT)) { ntf_busy = false; return; }
    if (usb_host_transfer_submit(t) != ESP_OK) ntf_busy = false;
}

/* the transfers live only while an adapter is plugged in: ~10 KB of the internal RAM DMA needs */
static void xfers_free(void) {
    for (int i = 0; i < RX_N; i++) if (rx[i]) { usb_host_transfer_free(rx[i]); rx[i] = NULL; }
    for (int i = 0; i < TX_N; i++) if (tx[i]) { usb_host_transfer_free(tx[i]); tx[i] = NULL; }
    if (ntf) { usb_host_transfer_free(ntf); ntf = NULL; }
    if (ctl) { usb_host_transfer_free(ctl); ctl = NULL; }
}
static bool xfers_alloc(void) {
    bool ok = usb_host_transfer_alloc(8 + 64, 0, &ctl) == ESP_OK && usb_host_transfer_alloc(64, 0, &ntf) == ESP_OK;
    for (int i = 0; ok && i < RX_N; i++) ok = usb_host_transfer_alloc(FRAME, 0, &rx[i]) == ESP_OK;
    for (int i = 0; ok && i < TX_N; i++) ok = usb_host_transfer_alloc(FRAME, 0, &tx[i]) == ESP_OK;
    if (!ok) xfers_free();
    return ok;
}

static void take_down(bool claimed_comm, bool claimed_data) {
    usb_host_client_handle_t c = usbport_client();
    if (ep_in) { usb_host_endpoint_halt(dev, ep_in); usb_host_endpoint_flush(dev, ep_in); }
    if (ep_out) { usb_host_endpoint_halt(dev, ep_out); usb_host_endpoint_flush(dev, ep_out); }
    if (ep_int) { usb_host_endpoint_halt(dev, ep_int); usb_host_endpoint_flush(dev, ep_int); }
    for (int w = 0; w < 100; w++) {
        bool busy = ntf_busy;
        for (int i = 0; i < RX_N; i++) busy |= rx_busy[i];
        for (int i = 0; i < TX_N; i++) busy |= tx_busy[i];
        if (!busy) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (claimed_data) usb_host_interface_release(c, dev, data_itf);
    if (claimed_comm) usb_host_interface_release(c, dev, comm_itf);
    usb_host_device_close(c, dev);
    dev = NULL; ep_in = ep_out = ep_int = 0;
    xfers_free();
}

static void bring_up(uint8_t addr) {
    usb_host_client_handle_t c = usbport_client();
    if (usb_host_device_open(c, addr, &dev) != ESP_OK) { dev = NULL; return; }
    const usb_config_desc_t *cd; const usb_device_desc_t *dd;
    ecm_t e;
    if (usb_host_get_device_descriptor(dev, &dd) != ESP_OK || usb_host_get_active_config_descriptor(dev, &cd) != ESP_OK || !ecm_find((const uint8_t *)cd, cd->wTotalLength, &e)) {
        usb_host_device_close(c, dev); dev = NULL; return;
    }
    uint16_t vid = dd->idVendor, pid = dd->idProduct;
    if (!wired_usb_wanted()) {
        say_line("USB: Ethernet adapter %04x:%04x plugged in, but one is already in use: one USB adapter at a time", vid, pid);
        usb_host_device_close(c, dev); dev = NULL; return;
    }
    if (!xfers_alloc()) {
        say_line("USB: Ethernet adapter %04x:%04x: no memory for its transfers", vid, pid);
        usb_host_device_close(c, dev); dev = NULL; return;
    }
    comm_itf = (uint8_t)e.comm; data_itf = (uint8_t)e.data; data_alt = (uint8_t)e.alt;
    ep_in = e.in; ep_out = e.out; ep_int = e.intr; mps_out = e.mps_out; mps_int = e.mps_int; mac_idx = (uint8_t)(e.mac > 0 ? e.mac : 0);
    gone = false;
    bool cc = usb_host_interface_claim(c, dev, comm_itf, 0) == ESP_OK;
    bool dc = usb_host_interface_claim(c, dev, data_itf, data_alt) == ESP_OK;
    if (!dc) {
        say_line("USB: Ethernet adapter %04x:%04x: its data interface could not be opened (the USB host has 8 channels: with a hub, unplug other devices)", vid, pid);
        ep_in = ep_out = ep_int = 0;
        take_down(cc, false); return;
    }
    if (!cc) ep_int = 0;                              /* no link notifications: a cable is taken as in */
    control(0x01, 0x0B, data_alt, data_itf, 0, NULL); /* SET_INTERFACE: the alternate setting with the endpoints */
    uint8_t mac[6];
    if (!mac_idx || !read_mac(mac)) {                 /* no address to read: our own, and every frame passed up */
        dcside_mac(mac, 2); mac[0] = (uint8_t)((mac[0] | 0x02) & 0xFE); mac[5] ^= 0x33;
        control(0x21, 0x43, 0x0F, comm_itf, 0, NULL);  /* SET_ETHERNET_PACKET_FILTER: promiscuous, all multicast, directed, broadcast */
    } else control(0x21, 0x43, 0x0E, comm_itf, 0, NULL);   /* all multicast, directed, broadcast */
    for (int i = 0; i < RX_N; i++) {
        rx[i]->device_handle = dev; rx[i]->bEndpointAddress = ep_in; rx[i]->num_bytes = FRAME;
        rx[i]->callback = rx_cb; rx[i]->context = (void *)(intptr_t)i; rx[i]->timeout_ms = 0;
    }
    for (int i = 0; i < TX_N; i++) {
        tx[i]->device_handle = dev; tx[i]->bEndpointAddress = ep_out; tx[i]->callback = tx_cb;
        tx[i]->context = (void *)(intptr_t)i; tx[i]->timeout_ms = 1000; tx_busy[i] = false;
    }
    wired_usb_attach(mac, true);
    say_line("USB: Ethernet adapter %04x:%04x (CDC-ECM) set up%s", vid, pid, ep_int ? "" : "; it gives no link state, a cable is taken as plugged in");
    if (ep_int) {
        uint16_t m = mps_int ? mps_int : 16, n = (uint16_t)(((16 + m - 1) / m) * m);
        if (n > 64) n = 64;
        ntf->device_handle = dev; ntf->bEndpointAddress = ep_int; ntf->num_bytes = n; ntf->callback = ntf_cb; ntf->timeout_ms = 0;
        ntf_busy = usb_host_transfer_submit(ntf) == ESP_OK;
    } else wired_usb_link(true);
    for (int i = 0; i < RX_N; i++) rx_busy[i] = usb_host_transfer_submit(rx[i]) == ESP_OK;
    while (!gone) {
        fr_t f;
        if (xQueueReceive(fq, &f, pdMS_TO_TICKS(100)) == pdTRUE) wired_usb_frame(f.b, f.n);
    }
    wired_usb_attach(mac, false);
    take_down(cc, true);
    { fr_t f; while (xQueueReceive(fq, &f, 0) == pdTRUE) free(f.b); }
    say_line("USB: Ethernet adapter %04x:%04x gone; frames in %lu, out %lu (%lu dropped: no free transfer), receive errors %lu",
             vid, pid, (unsigned long)cnt.rx, (unsigned long)cnt.tx, (unsigned long)cnt.tx_full, (unsigned long)cnt.rx_err);
}

static void task(void *arg) {
    (void)arg;
    for (;;) {
        uint8_t addr;
        if (xQueueReceive(q, &addr, portMAX_DELAY) == pdTRUE) bring_up(addr);
    }
}

void usbeth_start(void) {
    q = xQueueCreate(4, 1);
    fq = xQueueCreate(16, sizeof(fr_t));
    ctl_done = xSemaphoreCreateBinary();
    if (!q || !fq || !ctl_done) return;
    if (xTaskCreateWithCaps(task, "usbeth", 3072, NULL, 8, NULL, MALLOC_CAP_SPIRAM) != pdPASS)   /* never touches the flash */
        xTaskCreate(task, "usbeth", 3072, NULL, 8, NULL);
}
#else
void usbeth_start(void) { }
bool usbeth_tx(const uint8_t *f, size_t n) { (void)f; (void)n; return false; }
#endif
