/* The cable defers SEND and RECV written to Sn_CR until the next frame's answer has gone out
   (spi_slave.c, 2026-12-13: the command ran in the ~0.6 us before KallistiOS's Sn_CR read-back
   and made that answer late). Here the same rules (W5_CMD hook): KallistiOS's receive and send
   sequences, the command run after the Sn_CR read's answer or before any other frame's, must
   give the Dreamcast exactly what running it at once gives.
   gcc -O1 tests/test_w5500_defer.c -o t && ./t */
#include <stdio.h>
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include <stdint.h>
#define W5_PUSH(b) ((void)(b))
static uint32_t pend;
static void cmd_in(int s, unsigned v);
#define W5_CMD(s, v) cmd_in((s), (v))
#include "../w5500_model.h"
w5_t w5;
static bool defer = true;
static void run_pend(void) { if (pend) { uint32_t p = pend; pend = 0; w5_command((int)(p >> 8 & 7), (uint8_t)p); } }
static void cmd_in(int s, unsigned v) {
    if (defer && (v == 0x20 || v == 0x40) && !pend) { pend = 0x10000u | (uint32_t)s << 8 | v; return; }
    run_pend();
    w5_command(s, (uint8_t)v);
}
/* one SPI frame the way spi_slave.c handles it: the header (pending command first unless this
   frame starts at Sn_CR), the first byte answered, then the command, then the rest */
static void frame(int bsb, int a, bool write, uint8_t *d, int n) {
    if ((a & 63) != W5S_CR) run_pend();
    uint8_t first = w5_read((uint8_t)bsb, (uint16_t)a);     /* the answer, from the candidates */
    run_pend();                                              /* w5_bsb_done */
    for (int i = 0; i < n; i++) {
        if (write) w5_write((uint8_t)bsb, (uint16_t)(a + i), d[i]);
        else d[i] = i ? w5_read((uint8_t)bsb, (uint16_t)(a + i)) : first;
    }
}
static uint16_t rd16(int bsb, int a) { uint8_t b[2]; frame(bsb, a, false, b, 2); return (uint16_t)(b[0] << 8 | b[1]); }
static void wr16(int bsb, int a, uint16_t v) { uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v }; frame(bsb, a, true, b, 2); }
static void wr8(int bsb, int a, uint8_t v) { frame(bsb, a, true, &v, 1); }
static uint8_t rd8(int bsb, int a) { uint8_t v; frame(bsb, a, false, &v, 1); return v; }
static void exec_cmd(uint8_t c) {                           /* KOS w5500_exec_cmd: write, then poll until 0 */
    wr8(1, W5S_CR, c);
    for (int i = 0; i < 100 && rd8(1, W5S_CR); i++) {}
}

static unsigned run(bool d, unsigned seed, char *trace, size_t cap) {
    defer = d; pend = 0;
    memset(&w5, 0, sizeof w5);
    w5_reset();
    wr8(1, W5S_RXBUF, 16); wr8(1, W5S_TXBUF, 16); wr8(1, W5S_MR, 0x04);
    exec_cmd(0x01);
    assert(w5.sock_open);
    size_t tn = 0; unsigned got = 0, sent = 0;
    uint8_t pkt[200];
    for (int round = 0; round < 2000; round++) {
        seed = seed * 1103515245u + 12345u;
        int n = (int)(seed >> 16) % 3, len = 60 + (int)(seed >> 8) % 120;
        for (int i = 0; i < n; i++) {                        /* frames from the network (core0) */
            memset(pkt, 0xff, 6); pkt[len - 1] = (uint8_t)round;
            if (!w5_net_rx(pkt, (uint16_t)len)) break;
        }
        if (round % 4 == 0) w5_refresh();                    /* the idle bookkeeping */
        if (round % 4 == 0) run_pend();
        for (;;) {                                           /* KOS w5500_rx_poll */
            uint16_t rsr = rd16(1, W5S_RX_RSR), rsr2 = rd16(1, W5S_RX_RSR);
            if (rsr != rsr2 || !rsr) break;
            uint16_t rd = rd16(1, W5S_RX_RD);
            uint16_t hl = rd16(3, rd);
            uint8_t last; frame(3, (uint16_t)(rd + hl - 1), false, &last, 1);
            tn += (size_t)snprintf(trace + tn, cap - tn, "r%u:%u ", hl, last);
            wr16(1, W5S_RX_RD, (uint16_t)(rd + hl));
            exec_cmd(0x40);
            got++;
            if (tn > cap - 64) tn = 0;
        }
        if (seed & 0x100) {                                  /* KOS send: TX_FSR, TX_WR, data, TX_WR, SEND */
            uint16_t fsr = rd16(1, W5S_TX_FSR);
            if (fsr >= 100) {
                uint16_t wr = rd16(1, W5S_TX_WR);
                uint8_t b[100]; memset(b, (uint8_t)round, sizeof b);
                frame(2, wr, true, b, 100);
                wr16(1, W5S_TX_WR, (uint16_t)(wr + 100));
                exec_cmd(0x20);
                sent++;
                tn += (size_t)snprintf(trace + tn, cap - tn, "s%u ", rd8(1, W5S_IR) & 0x10);
            }
            while (w5_net_tx_peek()) w5_net_tx_pop();        /* core0 takes them */
        }
    }
    run_pend();
    assert(w5.n_recv_bad == 0);
    return got * 10000 + sent;
}

int main(void) {
    static char a[1 << 16], b[1 << 16];
    for (unsigned seed = 1; seed <= 20; seed++) {
        unsigned x = run(false, seed, a, sizeof a), y = run(true, seed, b, sizeof b);
        assert(x == y);
        assert(!strcmp(a, b));
        assert(x / 10000 > 1000 && x % 10000 > 500);
    }
    printf("OK: SEND and RECV run after the Sn_CR read-back: the Dreamcast reads the same in 20 runs of 2000 polls\n");
    return 0;
}
