/* isp.h: blocks, CRC, the three copies of the ISP settings */
#include <stdlib.h>
#include "isp.h"
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static uint8_t part[16384];
static void put(uint8_t *d, size_t off, const char *s) { memcpy(d + off, s, strlen(s)); }

int main(void) {
    memset(part, 0xFF, sizeof part);
    memset(part, 0, 64); memcpy(part, "KATANA_FLASH____", 16); part[16] = 2;
    CHECK(isp_bitmap_bytes(16384) == 64 && isp_blocks(16384) == 254);
    isp_all_t a; isp_read(part, sizeof part, &a);
    CHECK(!a.dk.present && !a.pw.present && !a.sega.present);

    uint8_t d[60];
    /* Dreamkey: C6 login/password/phone, C7 rest of the phone, C8 DNS (offsets are block offsets - 2) */
    memset(d, 0, 60); put(d, 0, "SEGA"); put(d, 4, "dream"); put(d, 32, "dreamcast"); put(d, 48, "111-1111"); CHECK(isp_append(part, sizeof part, 0xC6, d));
    memset(d, 0, 60); CHECK(isp_append(part, sizeof part, 0xC7, d));
    memset(d, 0, 60); d[48] = 46; d[49] = 101; d[50] = 91; d[51] = 123; CHECK(isp_append(part, sizeof part, 0xC8, d));
    /* PlanetWeb: 80 'PWBrowser', C0 login/password/area code/phone, C1 phone, C2 DNS 0.0.0.0 */
    memset(d, 0, 60); put(d, 0, "PWBrowser"); CHECK(isp_append(part, sizeof part, 0x80, d));
    memset(d, 0, 60); put(d, 4, "SEGA"); put(d, 8, "blaskkaffe"); put(d, 36, "x"); put(d, 57, "555"); CHECK(isp_append(part, sizeof part, 0xC0, d));
    memset(d, 0, 60); put(d, 0, "1111"); CHECK(isp_append(part, sizeof part, 0xC1, d));
    memset(d, 0, 60); CHECK(isp_append(part, sizeof part, 0xC2, d));
    memset(d, 0, 60); put(d, 30, "ATX3"); CHECK(isp_append(part, sizeof part, 0x82, d));
    isp_read(part, sizeof part, &a);
    CHECK(a.dk.present && !strcmp(a.dk.login, "dream") && a.dk.pass_set && !strcmp(a.dk.phone, "111-1111") && a.dk.dns1[0] == 46);
    CHECK(a.pw.present && !strcmp(a.pw.login, "blaskkaffe") && a.pw.pass_set && !strcmp(a.pw.phone, "5551111") && a.pw.has_dns && !a.pw.dns1[0]);
    CHECK(!strcmp(a.pw.modem, "ATX3") && !a.sega.present);
    char t[120]; isp_set_text(&a.pw, t, sizeof t); CHECK(!strcmp(t, "login blaskkaffe, password set, phone 5551111, DNS auto"));
    isp_set_text(&a.sega, t, sizeof t); CHECK(!strcmp(t, "none"));
    /* a newer version of a block wins; a block with a bad CRC does not count */
    memset(d, 0, 60); put(d, 4, "SEGA"); put(d, 8, "dream"); put(d, 36, "dreamcast"); put(d, 52, "("); put(d, 57, "111"); CHECK(isp_append(part, sizeof part, 0xC0, d));
    isp_read(part, sizeof part, &a); CHECK(!strcmp(a.pw.login, "dream"));
    memset(d, 0, 60); put(d, 4, "SEGA"); put(d, 8, "broken"); CHECK(isp_append(part, sizeof part, 0xC0, d));
    part[(9 + 1) * 64 + 20] ^= 1;                     /* user block 9 (physical 10): the broken one */
    isp_read(part, sizeof part, &a); CHECK(!strcmp(a.pw.login, "dream"));
    /* SEGA E blocks */
    memset(d, 0, 60); put(d, 52, "dream"); CHECK(isp_append(part, sizeof part, 0xE8, d));
    memset(d, 0, 60); put(d, 40, "dc"); CHECK(isp_append(part, sizeof part, 0xE9, d));
    memset(d, 0, 60); put(d, 0, "SEGA"); d[20] = 10; d[21] = 0; d[22] = 0; d[23] = 1; CHECK(isp_append(part, sizeof part, 0xE0, d));
    isp_read(part, sizeof part, &a);
    CHECK(a.sega.present && !strcmp(a.sega.login, "dream") && a.sega.pass_set && a.sega.dns1[0] == 10 && a.sega.dns1[3] == 1);
    char dg[40]; isp_digits("(555) 111-1111", dg, sizeof dg); CHECK(!strcmp(dg, "5551111111"));
    /* not a partition */
    part[0] = 'X'; isp_read(part, sizeof part, &a); CHECK(!a.dk.present);
    printf("isp: ok\n");
    return 0;
}
