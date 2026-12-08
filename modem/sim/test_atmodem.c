/* The AT layer (lib/atmodem.c) on its own. Its answers are read with DC-PicoLink's own USB
 * modem parsers (../firmware/usbmodem_model.h, what the ESP32 runs) when the modem sits in the
 * dc-picolink repo, so the two cannot drift apart. */
#include "../lib/atmodem.h"
#include <stdio.h>
#include <string.h>
#if __has_include("../../firmware/usbmodem_model.h")
#include "../../firmware/usbmodem_model.h"
#define HAVE_PL 1
#else
#define HAVE_PL 0
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static char outb[4096];
static int nout;
static bool dcd;
static void wr(void *u, const uint8_t *p, size_t n) { (void)u; memcpy(outb + nout, p, n); nout += (int)n; outb[nout] = 0; }
static void setdcd(void *u, bool on) { (void)u; dcd = on; }
static atm_t at;
static line_t line;
static uint32_t t;

static void send(const char *s) { nout = 0; outb[0] = 0; atm_host_input(&at, (const uint8_t *)s, strlen(s), t); }
static void sendn(const void *s, size_t n) { nout = 0; outb[0] = 0; atm_host_input(&at, s, n, t); }
static bool has(const char *s) { return strstr(outb, s) != NULL; }

#if HAVE_PL
static int pl_result(void)                /* the last result PicoLink's parser sees in outb */
{
    usbm_rx_t r; usbm_init(&r);
    int last = USBM_NONE;
    for (int i = 0; i < nout; i++) { int e = usbm_line_byte(&r, (uint8_t)outb[i]); if (e) last = e; }
    return last;
}
#endif

int main(void)
{
    line_config_t cfg;
    line_config_defaults(&cfg);
    cfg.host_control = true;
    line_init(&line, &cfg);
    atm_io_t io = { .write = wr, .set_dcd = setdcd };
    atm_init(&at, &line, &io, "RP2350 soft modem");

    send("AT\r");                CHECK(!strcmp(outb, "AT\r\r\nOK\r\n"));       /* echo on after reset */
    send("ATE0W2\r\n");          CHECK(!strcmp(outb, "ATE0W2\r\r\nOK\r\n"));   /* the echo stops after this line */
    send("AT\r");                CHECK(!strcmp(outb, "\r\nOK\r\n"));
    send("atz0\r");              CHECK(has("OK"));
    send("ATE0\r");
    send("ATV0\r");              CHECK(!strcmp(outb, "0\r"));
    send("ATV1Q0X4&C1&D2S0=0\r"); CHECK(!strcmp(outb, "\r\nOK\r\n"));
    send("ATQ0 V1 E1 S0=0 &C1 &D2 +FCLASS=0\r"); CHECK(has("OK"));        /* wvdialconf's probe (DreamPi finds the modem with it) */
    send("ATE0\r");
    send("AT+XYZ\r");            CHECK(has("ERROR"));
    send("ATS7=30\r");           send("ATS7?\r"); CHECK(has("030"));
    send("ATI\r");               CHECK(has("RP2350 soft modem") && has("OK"));
    send("AT+GMM\r");            CHECK(has("RP2350 soft modem"));
    send("hello\r");             CHECK(nout == 0);                            /* no AT: ignored */
    send("+++ATH0\r");           CHECK(has("OK"));                            /* dreampi's +++ in command mode */
    send("ATD555\r");            CHECK(has("NO CARRIER"));                    /* calling out: not yet */
    send("AT+FCLASS=?\r");       CHECK(has("0,8"));
    send("AT+FCLASS=8.0\r");     CHECK(has("OK"));
    send("AT+FCLASS?\r");        CHECK(has("\r\n8\r\n"));
    send("AT+VSM=?\r");          CHECK(has("8-BIT UNSIGNED PCM") && has("OK"));
#if HAVE_PL
    { char pick[32]; CHECK(usbm_vsm_pick(outb, pick, sizeof pick) && !strcmp(pick, "AT+VSM=1,8000")); }
    CHECK(pl_result() == USBM_OK);
#endif
    send("AT+VSM=1,8000\r");     CHECK(has("OK"));
    send("AT+VSM=128,8000,0,0\r"); CHECK(has("OK"));
    send("AT+VSM=4,8000\r");     CHECK(has("ERROR"));
    send("AT+MS=V32B,0,9600,12000\r"); CHECK(has("OK") && line.cfg_pending &&
        line.pending_cfg.v32_rates == (V32_RATE_9600 | V32_RATE_12000) && !line.pending_cfg.v22_enable);
    send("AT+MS=V22B\r");       CHECK(has("ERROR"));                       /* the first one is not taken yet */
    { int16_t z[40] = { 0 }; line_process(&line, z, z, 40, false); }       /* on-hook: taken over */
    CHECK(!line.cfg_pending && line.cfg.v32_rates == (V32_RATE_9600 | V32_RATE_12000));
    send("AT+MS=V22,0\r");      CHECK(has("OK"));
    { int16_t z[40] = { 0 }; line_process(&line, z, z, 40, false); }
    CHECK(!line.cfg.v32_enable && line.cfg.max_rate == 1200);
    send("AT+MS?\r");           CHECK(has("+MS: V22,0"));
    send("AT+MS=V17\r");        CHECK(has("ERROR"));
    send("AT+MS=V32B,1,4800,14400\r");
    { int16_t z[40] = { 0 }; line_process(&line, z, z, 40, false); }
    send("AT+VLS=1\r");          CHECK(has("OK"));
    send("AT+VTX\r");            CHECK(has("CONNECT") && at.mode == ATM_VTX && line.voice_on);
#if HAVE_PL
    CHECK(pl_result() == USBM_CONNECT);
#endif
    /* voice data: DLE DLE is one 0x10 sample, DLE ETX ends it */
    { uint8_t v[] = { 0x80, 0x10, 0x10, 0x81, 0x10, 'x', 0x82 }; sendn(v, sizeof v); }
    { uint8_t b[8]; size_t k = spsc_read(&line.voice, b, sizeof b);
      CHECK(k == 4 && b[0] == 0x80 && b[1] == 0x10 && b[2] == 0x81 && b[3] == 0x82); }
    /* a digit from the line comes out as DLE + digit, and PicoLink's voice parser reads it */
    nout = 0; atm_line_event(&at, LEV_DIGIT, '7', NULL);
    CHECK(nout == 2 && outb[0] == 0x10 && outb[1] == '7');
#if HAVE_PL
    { usbm_rx_t r; usbm_init(&r); char d = 0; for (int i = 0; i < nout; i++) { char c = usbm_voice_byte(&r, (uint8_t)outb[i]); if (c) d = c; } CHECK(d == '7'); }
#endif
    sendn("\0\x10\x03\r\n", 5);  CHECK(has("OK") && at.mode == ATM_CMD && !line.voice_on);
    /* flow control: the voice FIFO full means the rest is not taken */
    send("AT+VTX\r");
    { static uint8_t big[LINE_FIFO_SIZE + 100]; memset(big, 0x80, sizeof big);
      nout = 0; size_t k = atm_host_input(&at, big, sizeof big, t); CHECK(k < sizeof big && k >= LINE_FIFO_SIZE - 1); }
    sendn("\x10\x03", 2);
    spsc_init(&line.voice, line.voice_buf, LINE_FIFO_SIZE);

    /* answer, CONNECT, data, +++ with guard times, ATO, ATH0 */
    send("ATA\r");               CHECK(at.mode == ATM_ANSWERING && line.answer_req && nout == 0);
    nout = 0; atm_line_event(&at, LEV_CONNECT, 14400, "V.32bis");
    CHECK(has("CONNECT 14400") && dcd && at.mode == ATM_DATA);
#if HAVE_PL
    CHECK(pl_result() == USBM_CONNECT);
#endif
    t += 2000; send("PPP");      { uint8_t b[8]; CHECK(spsc_read(&line.to_dc, b, 8) == 3); }
    t += 1100; send("+");  t += 100; send("+"); t += 100; send("+");
    atm_poll(&at, t += 500);     CHECK(at.mode == ATM_DATA);                  /* guard time not over */
    nout = 0; atm_poll(&at, t += 600); CHECK(at.mode == ATM_ONLINE_CMD && has("OK") && dcd);
    { uint8_t b[8]; spsc_read(&line.to_dc, b, 8); }
    send("ATO\r");               CHECK(at.mode == ATM_DATA && has("CONNECT 14400"));
    /* '+++' without the guard time before it is data */
    t += 10; send("a+++");       atm_poll(&at, t += 2000); CHECK(at.mode == ATM_DATA);
    { uint8_t b[16]; spsc_read(&line.to_dc, b, 16); }
    /* received data goes to the host */
    spsc_write(&line.from_dc, (const uint8_t *)"DCDATA", 6);
    nout = 0; atm_poll(&at, t += 1); CHECK(nout == 6 && !memcmp(outb, "DCDATA", 6));
    /* NO CARRIER from the line */
    nout = 0; atm_line_event(&at, LEV_NO_CARRIER, 0, NULL);
    CHECK(has("NO CARRIER") && !dcd && at.mode == ATM_CMD);
#if HAVE_PL
    { usbm_rx_t r; usbm_init(&r); bool nc = false; for (int i = 0; i < nout; i++) nc |= usbm_data_byte(&r, (uint8_t)outb[i]); CHECK(nc); }
#endif
    /* DTR off during a call hangs up */
    line.host_hangup = false;
    send("ATA\r"); atm_line_event(&at, LEV_CONNECT, 2400, "V.22bis");
    atm_set_dtr(&at, false);     atm_poll(&at, t += 500); atm_set_dtr(&at, true); atm_poll(&at, t += 10);
    CHECK(at.mode == ATM_DATA && dcd && !line.host_hangup);                  /* port closed and opened again (dreampi -> pppd) */
    atm_set_dtr(&at, false);     atm_poll(&at, t += 1900); CHECK(at.mode == ATM_DATA);
    atm_poll(&at, t += 200);     CHECK(at.mode == ATM_CMD && !dcd && line.host_hangup);   /* off for 2 s: hang up */
    atm_set_dtr(&at, true);
    /* ATA with nobody answering: NO CARRIER after S7 */
    send("ATS7=5\r"); send("ATA\r");
    nout = 0; atm_poll(&at, t += 11000); CHECK(has("NO CARRIER") && at.mode == ATM_CMD);

    printf("%s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
