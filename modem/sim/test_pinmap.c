/* Pin map check for the modem on an RP2350-Zero in DC-PicoLink's zero-stack.
 *
 * Reads firmware/rp2350/src/board.h, the ESP32 link pins in
 * firmware/esp32s3/main/Kconfig.projbuild and, when the modem sits in the
 * dc-picolink repo, PicoLink's zero-stack pins (../firmware/main.c, dcmode.h), and checks:
 *  - every modem pin exists on the Zero (edge GP0-15, GP26-29; pads GP17-25), none twice
 *  - none of PicoLink's zero-stack pins is used (link GP3-8, Dreamcast GP9-13, slot card,
 *    sense GP29); the RGB LED GP16 is the one shared pin
 *  - RP2350 pin functions: I2C1 SDA/SCL, a GPOUT pin for MCLK, consecutive I2S inputs
 *  - the stack: the link is on GP0/GP1, which sit over the SuperMini's GPIO43/44, and the
 *    ESP32 transmits on the pin over the RP2350's RX (so nothing drives against its TX)
 * Run from modem/. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static char *slurp(const char *f)
{
    FILE *fp = fopen(f, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END); long n = ftell(fp); rewind(fp);
    char *b = malloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, fp) != (size_t)n) exit(1);
    b[n] = 0; fclose(fp); return b;
}

/* "#define NAME value" anywhere in s (first one) */
static int def(const char *s, const char *name)
{
    char key[64]; snprintf(key, sizeof key, "#define %s ", name);
    const char *p = strstr(s, key);
    if (!p) { printf("missing %s\n", name); exit(1); }
    p += strlen(key);
    while (*p == ' ') p++;
    return atoi(p);
}

/* PicoLink main.c: value inside "#if DC_PIN_BASE == 9" (the zero-stack) or outside any such block */
static int def_zero(const char *src, const char *name)
{
    const char *p = src; char key[64]; snprintf(key, sizeof key, "#define %s ", name);
    int inz = 0, found = -1;
    while (*p) {
        const char *e = strchr(p, '\n'); size_t n = e ? (size_t)(e - p) : strlen(p);
        char line[256]; snprintf(line, sizeof line, "%.*s", (int)(n < 255 ? n : 255), p);
        if (!strncmp(line, "#if DC_PIN_BASE == 9", 20)) inz = 1;
        else if (inz && !strncmp(line, "#else", 5)) inz = 2;
        else if (!strncmp(line, "#endif", 6)) inz = 0;
        if (!strncmp(line, key, strlen(key)) && inz != 2) found = atoi(line + strlen(key));
        if (!e) break;
        p = e + 1;
    }
    return found;
}

static int kconfig_default(const char *s, const char *name)
{
    char key[64]; snprintf(key, sizeof key, "config %s\n", name);
    const char *p = strstr(s, key);
    if (!p) { printf("missing %s\n", name); exit(1); }
    p = strstr(p, "default ");
    return atoi(p + 8);
}

static int on_zero(int g) { return (g >= 0 && g <= 15) || (g >= 26 && g <= 29) || (g >= 17 && g <= 25); }

int main(void)
{
    char *b = slurp("firmware/rp2350/src/board.h");
    char *k = slurp("firmware/esp32s3/main/Kconfig.projbuild");
    if (!b || !k) { printf("run from modem/\n"); return 1; }

    struct { const char *n; int g; } m[] = {
        { "PIN_LINK_RX", 0 }, { "PIN_LINK_TX", 0 }, { "PIN_I2C_SDA", 0 }, { "PIN_I2C_SCL", 0 },
        { "PIN_I2S_ADCDAT", 0 }, { "PIN_I2S_BCLK", 0 }, { "PIN_I2S_LRCLK", 0 }, { "PIN_I2S_DACDAT", 0 },
        { "PIN_MCLK", 0 }, { "PIN_HOOK", 0 }, { "PIN_LINE_FEED", 0 }, { "PIN_DSP_LOAD", 0 },
    };
    int nm = (int)(sizeof m / sizeof m[0]);
    for (int i = 0; i < nm; i++) m[i].g = def(b, m[i].n);
    int led = def(b, "PIN_LED_WS2812");
    for (int i = 0; i < nm; i++) printf("%s=%d ", m[i].n + 4, m[i].g);
    printf("LED=%d\n", led);

    /* on the Zero, all different, the LED is the on-board one */
    for (int i = 0; i < nm; i++) {
        CHECK(on_zero(m[i].g));
        CHECK(m[i].g != led);
        for (int j = i + 1; j < nm; j++) CHECK(m[i].g != m[j].g);
    }
    CHECK(led == 16);

    /* RP2350 pin functions */
    int sda = def(b, "PIN_I2C_SDA"), scl = def(b, "PIN_I2C_SCL");
    CHECK(strstr(b, "#define CODEC_I2C        i2c1") != NULL);
    CHECK(sda % 4 == 2 && scl % 4 == 3);                         /* I2C1 SDA/SCL */
    int mclk = def(b, "PIN_MCLK");
    CHECK(mclk == 13 || mclk == 15 || mclk == 21 || mclk == 23 || mclk == 24 || mclk == 25);
    int adc = def(b, "PIN_I2S_ADCDAT");
    CHECK(def(b, "PIN_I2S_BCLK") == adc + 1 && def(b, "PIN_I2S_LRCLK") == adc + 2);

    /* the stack: Zero GP0/GP1 over SuperMini GPIO43/44, straight pairs */
    int rx = def(b, "PIN_LINK_RX"), tx = def(b, "PIN_LINK_TX");
    static const int over[3] = { 43, 44, 1 };
    CHECK(rx <= 1 && tx <= 1);
    if (rx <= 1 && tx <= 1) {
        CHECK(kconfig_default(k, "DCM_LINK_TX_PIN") == over[rx]);  /* ESP32 TX onto our RX */
        CHECK(kconfig_default(k, "DCM_LINK_RX_PIN") == over[tx]);
    }
    CHECK(kconfig_default(k, "DCM_LINK_BAUD") == def(b, "LINK_BAUD"));

    /* PicoLink's zero-stack pins */
    char *pl = slurp("../firmware/main.c"), *dm = slurp("../firmware/dcmode.h");
    if (!pl || !dm) {
        printf("SKIP PicoLink check (not inside the dc-picolink repo)\n");
    } else {
        int used[32] = { 0 };
        const char *names[] = { "PIN_SDC_SCK", "PIN_SDC_MOSI", "PIN_SDC_MISO", "PIN_SDC_CS",
                                "PIN_LSPI_DR", "PIN_LSPI_HS", "PIN_LSPI_MISO", "PIN_LSPI_CS",
                                "PIN_LSPI_SCK", "PIN_LSPI_MOSI" };
        for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
            int g = def_zero(pl, names[i]);
            CHECK(g >= 0 && g < 30);
            if (g >= 0 && g < 32) used[g] = 1;
        }
        for (int g = 9; g <= 13; g++) used[g] = 1;               /* the Dreamcast, DC_PIN_BASE 9 */
        CHECK(strstr(dm, "#define DC_POWER_PIN      29") != NULL);
        used[29] = 1;                                            /* sense wire */
        CHECK(def_zero(pl, "PIN_LED") == led);                   /* the one shared pin */
        int nused = 0;
        for (int g = 0; g < 32; g++) nused += used[g];
        for (int i = 0; i < nm; i++) {
            if (used[m[i].g]) printf("  %s (GP%d) is PicoLink's\n", m[i].n, m[i].g);
            CHECK(!used[m[i].g]);
        }
        printf("PicoLink zero-stack uses %d pins (+ LED); free for the modem:", nused);
        for (int g = 0; g < 30; g++) {
            int mine = 0;
            for (int i = 0; i < nm; i++) mine |= m[i].g == g;
            if (on_zero(g) && !used[g] && g != 16) printf(" GP%d%s", g, mine ? "*" : "");
        }
        printf("  (* = taken)\n");
    }
    if (fails) { printf("%d FAILED\n", fails); return 1; }
    printf("pin map OK\n");
    return 0;
}
