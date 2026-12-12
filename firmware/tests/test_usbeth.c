/* Host test: usbeth_model.h, USB Ethernet adapters' descriptors (CDC-ECM). */
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "../usbeth_model.h"

static int fails;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL %s (line %d)\n", m, __LINE__); fails++; } } while (0)

int main(void) {
    /* an RTL8153's configuration 2 as Linux's lsusb shows it (ECM) */
    static const uint8_t ecm[] = {
        9,2, 80,0, 2,2,0,0xA0,50,
        9,4, 0,0,1, 2,6,0, 5,                         /* comm: CDC ECM */
        5,0x24,0x00, 0x10,0x01,                        /* header */
        5,0x24,0x06, 0,1,                              /* union */
        13,0x24,0x0F, 3, 0,0,0,0, 0xEA,0x05, 0,0, 0,  /* Ethernet: iMACAddress 3, max segment 1514 */
        7,5, 0x83,3, 16,0, 8,                          /* interrupt IN */
        9,4, 1,0,0, 0x0A,0,0, 0,                       /* data alt 0: no endpoints */
        9,4, 1,1,2, 0x0A,0,0, 0,                       /* data alt 1 */
        7,5, 0x81,2, 64,0, 0,
        7,5, 0x02,2, 64,0, 0,
    };
    ecm_t e;
    CHECK(ecm_find(ecm, sizeof ecm, &e), "ECM found");
    CHECK(e.comm == 0 && e.data == 1 && e.alt == 1 && e.in == 0x81 && e.out == 0x02 && e.intr == 0x83 && e.mac == 3 && e.mps_out == 64 && e.mps_int == 16, "ECM fields");
    /* its vendor configuration 1, and a CDC-ACM modem: not ECM */
    static const uint8_t vendor[] = { 9,2,39,0,1,1,0,0xA0,50, 9,4,0,0,3,0xFF,0xFF,0,0, 7,5,0x81,2,64,0,0, 7,5,0x02,2,64,0,0, 7,5,0x83,3,2,0,8 };
    CHECK(!ecm_find(vendor, sizeof vendor, &e), "vendor mode is not ECM");
    static const uint8_t acm[] = { 9,2,67,0,2,1,0,0x80,50, 9,4,0,0,1,2,2,1,0, 5,0x24,0,0x10,1, 7,5,0x83,3,8,0,16,
                                   9,4,1,0,2,0x0A,0,0,0, 7,5,0x81,2,64,0,0, 7,5,0x02,2,64,0,0 };
    CHECK(!ecm_find(acm, sizeof acm, &e), "a modem (ACM) is not ECM");
    /* a broken (short) descriptor does not read past its end */
    CHECK(!ecm_find(ecm, 30, &e), "cut descriptor");
    /* the MAC string */
    uint8_t s[26] = { 26, 3 }; const char *hex = "00e04c68a1B2";
    for (int i = 0; i < 12; i++) s[2 + i * 2] = (uint8_t)hex[i];
    uint8_t mac[6];
    CHECK(ecm_mac_parse(s, sizeof s, mac) && mac[0] == 0x00 && mac[1] == 0xE0 && mac[2] == 0x4C && mac[5] == 0xB2, "MAC string");
    s[4] = 'x';
    CHECK(!ecm_mac_parse(s, sizeof s, mac), "bad MAC string refused");
    /* which adapters get configuration 2 */
    uint8_t c = 0;
    CHECK(ecm_config_for(0x0BDA, 0x8153, 2, &c) && c == 2, "RTL8153 -> 2");
    CHECK(!ecm_config_for(0x0BDA, 0x8153, 1, &c), "one configuration only: left alone");
    CHECK(!ecm_config_for(0x0B95, 0x1790, 2, &c), "ASIX: left alone");
    printf(fails ? "usbeth: %d failures\n" : "usbeth: all ok (RTL8153 ECM found, vendor mode and modems not, cut descriptor, MAC string, configuration 2 list)\n", fails);
    return fails != 0;
}
