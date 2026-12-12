/*
 * A line test for dccheck (2026-12-12): UDP port 32771. "DCBURST <count> <size>" from the
 * Dreamcast gets <count> datagrams of <size> bytes back, numbered, with a known pattern, sent
 * as fast as the line takes them (one every size*10/baud on a serial call, so the serial queue
 * never drops one). dccheck counts what arrives and checks every byte: loss on the way to the
 * Dreamcast without KallistiOS's TCP in the result (no official game uses it; its FIN handling
 * made page downloads look stalled). Only the Dreamcast's own addresses are answered: no burst
 * for anyone on the home network.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "lwip/sockets.h"
#include "app.h"

#define BURST_PORT 32771
#define BURST_MAX_N 128
#define BURST_MAX_SZ 1400

static bool from_dc(uint32_t a) {                     /* network order */
    return a && (a == ppp_dc_ip() || a == dc_eth_dc_ip() || a == wired_dc_ip());
}

static void task(void *arg) {
    (void)arg;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) { say_line("line test: no socket"); vTaskDelete(NULL); return; }
    struct sockaddr_in me = { .sin_family = AF_INET, .sin_port = htons(BURST_PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(s, (struct sockaddr *)&me, sizeof me) < 0) { say_line("line test: port %d busy", BURST_PORT); close(s); vTaskDelete(NULL); return; }
    static uint8_t b[BURST_MAX_SZ];
    for (;;) {
        struct sockaddr_in from; socklen_t fl = sizeof from;
        int k = recvfrom(s, b, sizeof b - 1, 0, (struct sockaddr *)&from, &fl);
        if (k <= 0) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        b[k] = 0;
        unsigned n = 0, sz = 0;
        if (sscanf((const char *)b, "DCBURST %u %u", &n, &sz) != 2 || !from_dc(from.sin_addr.s_addr)) continue;
        if (n < 1) n = 1;
        if (n > BURST_MAX_N) n = BURST_MAX_N;
        if (sz < 16) sz = 16;
        if (sz > BURST_MAX_SZ) sz = BURST_MAX_SZ;
        /* serial: one datagram per its time on the wire (+ PPP/IP/UDP headers and escapes) */
        uint32_t baud = link_port_baud();
        uint32_t gap_ms = ppp_srv_up() && baud ? (uint32_t)(((uint64_t)(sz + 60) * 11 * 1000) / baud) + 1 : 2;
        say_line("line test: %u datagrams of %u bytes to the Dreamcast, one every %lu ms", n, sz, (unsigned long)gap_ms);
        for (unsigned i = 0; i < n; i++) {
            b[0] = (uint8_t)(i >> 8); b[1] = (uint8_t)i; b[2] = (uint8_t)(n >> 8); b[3] = (uint8_t)n;
            for (unsigned j = 4; j < sz; j++) b[j] = (uint8_t)(i * 7 + j * 13 + (j >> 8));
            sendto(s, b, sz, 0, (struct sockaddr *)&from, fl);
            vTaskDelay(pdMS_TO_TICKS(gap_ms) ? pdMS_TO_TICKS(gap_ms) : 1);
        }
    }
}

void burst_start(void) {                             /* stack in PSRAM: it never touches the flash */
    if (xTaskCreateWithCaps(task, "linetest", 3072, NULL, 4, NULL, MALLOC_CAP_SPIRAM) != pdPASS)
        xTaskCreate(task, "linetest", 3072, NULL, 4, NULL);
}
