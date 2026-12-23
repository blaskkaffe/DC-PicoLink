/*
 * USB modem on the ESP32's own USB port (the board is the USB host).
 *
 * The Dreamcast's built-in modem is joined to a USB voice modem by a phone cord (with a line
 * voltage inducer if the Dreamcast needs one), exactly as with a DreamPi. What dreampi.py does:
 *   1. ATZ0, ATE0; voice mode (AT+FCLASS=8, AT+VLS=1, AT+VSM=1,8000, AT+VTX) and a dial tone
 *   2. the modem reports each key the Dreamcast dials (DLE + digit); 2 s without a key ends the
 *      number: stop the tone, hang up, reset (ATZ0, AT&F0, ATE0W2)
 *   3. 8 seconds after the number: ATA, wait for CONNECT
 *   4. the bytes are PPP (ppp_srv.c, the same server as for the serial cable) until NO CARRIER,
 *      or they go to DCNet (dcnet.c) when the number started with *69 or "*69" came just before
 *      it (DreamPi's netlink.py), or the page says every call goes to DCNet
 * The parsing is in ../../firmware/usbmodem_model.h (host-tested).
 *
 * The USB port then no longer shows the ESP32's console: build with sdkconfig.modem, which
 * moves the console to UART0 (GPIO43/44). The log on the web page is not affected.
 * To flash again: hold BOOT while plugging the board into the computer.
 */
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include "sdkconfig.h"
#include "app.h"

#if CONFIG_DCL_USB_MODEM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "usb/usb_host.h"
#include "usb/cdc_acm_host.h"
#include "usbmodem_model.h"
#include "dcnet_model.h"
#include "netlink_model.h"
#include "freertos/stream_buffer.h"

static const char *TAG = "usbmodem";

enum { PH_CMD, PH_VOICE, PH_DATA };
enum { EV_RESP, EV_DIGIT, EV_GONE, EV_CALL_OVER };
typedef struct { uint8_t what; uint8_t val; } ev_t;

static QueueHandle_t evq;
static SemaphoreHandle_t devlk;              /* guards dev against a write during close */
static cdc_acm_dev_hdl_t dev;
static usbm_rx_t rx;
static volatile int phase = PH_CMD;
static volatile bool to_data;                /* the next CONNECT starts the data phase */
static char connect_line[64];
static uint8_t tone[USBM_TONE_N];

static const char *state = "no modem plugged in";
static volatile bool present;
static volatile bool yielding;               /* closed so the cable can have the USB channels (usbport.c) */
static volatile bool opening;                /* a modem is being opened (not present yet) */
static char usb_id[12] = "";
static struct { uint32_t calls, answered, failed, bytes_in, bytes_out; char dial[24]; } cnt;
static volatile bool via_dcnet;              /* this call goes to DCNet, not our PPP server */
static volatile bool to_stream;              /* the data goes to netlink.c (um_read) */
static StreamBufferHandle_t nlq;             /* modem -> netlink.c */
static volatile bool carrier;                /* the two modems are connected */
static volatile bool dcd_seen, dcd;          /* the modem reports DCD (serial state) */
static uint32_t stream_drop;
static volatile uint32_t call_in;            /* bytes after CONNECT in this call (from data_cb) */
static volatile bool call_nc;                /* ... and NO CARRIER was the end of them */
static bool plain_next;                      /* answer the next call without error correction (usbm_plain_next) */
static char capbuf[400];                     /* the modem's raw answer to a query (AT+VSM=?, AT+GMM ...) */
static volatile size_t caplen;
static volatile bool capturing;
static char vsm_cmd[24];                     /* the voice-mode command that worked with this modem */
static uint8_t usb_intf;                     /* the USB interface the modem answered on */
static int64_t prefix_ms = -100000;          /* when "*69" was last dialled on its own */

#define say say_line

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
static void push(uint8_t what, uint8_t val) { ev_t e = { what, val }; xQueueSend(evq, &e, 0); }

/* ---- from the modem (the CDC driver's task) ---- */
static bool data_cb(const uint8_t *d, size_t n, void *arg) {
    (void)arg;
    cnt.bytes_in += (uint32_t)n;
    if (phase != PH_VOICE) tracelog_serial(true, true, d, n);   /* the line's audio while the tone plays: not traffic */
    size_t i = 0;
    if (capturing && phase == PH_CMD) {
        size_t c = caplen;
        for (size_t k = 0; k < n && c < sizeof capbuf - 1; k++) capbuf[c++] = (char)d[k];
        capbuf[c] = 0; caplen = c;
    }
    if (phase == PH_CMD) {
        for (; i < n && phase == PH_CMD; i++) {
            int e = usbm_line_byte(&rx, d[i]);
            if (!e) continue;
            if (e == USBM_CONNECT) {
                memcpy(connect_line, rx.line, sizeof connect_line);
                if (to_data) { to_data = false; phase = PH_DATA; carrier = true; }
            }
            push(EV_RESP, (uint8_t)e);
        }
        ser_mon_add(true, d, i);                 /* the modem's answers show in the page's serial monitor */
    }
    if (phase == PH_VOICE) {
        for (; i < n; i++) { char c = usbm_voice_byte(&rx, d[i]); if (c) push(EV_DIGIT, (uint8_t)c); }
    } else if (phase == PH_DATA && i < n) {
        bool over = false;
        for (size_t k = i; k < n; k++) over |= usbm_data_byte(&rx, d[k]);
        call_in += (uint32_t)(n - i);
        if (over) { carrier = false; call_nc = true; }
        if (to_stream) { size_t w = xStreamBufferSend(nlq, d + i, n - i, 0); stream_drop += (uint32_t)(n - i - w); }
        else if (via_dcnet) dcnet_from_dc(d + i, n - i);
        else ppp_modem_bytes(d + i, n - i);
        if (over) push(EV_RESP, USBM_NO_CARRIER);
    }
    return true;
}

static void event_cb(const cdc_acm_host_dev_event_data_t *ev, void *arg) {
    (void)arg;
    if (ev->type == CDC_ACM_HOST_DEVICE_DISCONNECTED) push(EV_GONE, 0);
    else if (ev->type == CDC_ACM_HOST_SERIAL_STATE) {
        bool c = ev->data.serial_state.bRxCarrier;
        if (c) dcd_seen = true;
        if (dcd_seen) { if (dcd && !c && phase == PH_DATA) carrier = false; dcd = c; }
    }
}

/* ---- to the modem ---- */
size_t usbmodem_write(const void *data, size_t len) {
    const uint8_t *p = data; size_t done = 0;
    if (phase != PH_VOICE) tracelog_serial(true, false, p, len);
    xSemaphoreTake(devlk, portMAX_DELAY);
    while (dev && done < len) {
        size_t c = len - done; if (c > 512) c = 512;
        if (cdc_acm_host_data_tx_blocking(dev, p + done, c, 500) != ESP_OK) break;
        done += c;
    }
    xSemaphoreGive(devlk);
    cnt.bytes_out += (uint32_t)done;
    return done;
}

void usbmodem_call_over(void) { push(EV_CALL_OVER, 0); }
/* usbport.c: the cable needs the modem's USB host channels (8 in all; hub + modem + cable need 9) */
bool usbmodem_yield(void) {
    if (!present && !opening) return false;
    if (!yielding) { yielding = true; if (present) push(EV_GONE, 0); }   /* an open in progress closes right after */
    return true;
}

/* wait for an event; false = time is up */
static bool wait_ev(ev_t *e, int ms) { return xQueueReceive(evq, e, pdMS_TO_TICKS(ms) + 1) == pdTRUE; }

static bool gone;                            /* the modem was unplugged (seen by the task) */

/* send a command, wait for `want` (USBM_OK or USBM_CONNECT). Other answers than ERROR/NO CARRIER/BUSY are skipped. */
static bool cmd(const char *c, int want, int ms) {
    ev_t e;
    while (xQueueReceive(evq, &e, 0) == pdTRUE)             /* old answers */
        if (e.what == EV_GONE) { gone = true; return false; }
    char t[48];
    int k = snprintf(t, sizeof t, "%s\r", c);
    ser_mon_add(false, (const uint8_t *)t, (size_t)k);
    if (usbmodem_write(t, (size_t)k) != (size_t)k) return false;
    int64_t end = now_ms() + ms;
    while (now_ms() < end) {
        if (!wait_ev(&e, 50)) continue;
        if (e.what == EV_GONE) { gone = true; return false; }
        if (e.what != EV_RESP) continue;
        if (e.val == want) return true;
        if (e.val == USBM_ERROR || e.val == USBM_NO_CARRIER || e.val == USBM_BUSY) return false;
    }
    return false;
}

static void pause_ms(int ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }

static const char *query(const char *c, int ms);
/* The modem's own report on the last call (AT#UD on Conexant chips such as 0572:1324: line quality,
   signal level, retrains, the rate each way, why it ended). A call at 14400 after 44 s of training on a
   line that usually gives 33600 (2026-12-17) needs it to tell the line from either modem. One line in the
   log; nothing if the modem does not know the command. */
static void call_report(void) {
    const char *r = query("AT#UD", 2500);
    if (!r || !r[0] || strstr(r, "ERROR")) return;
    char line[480]; size_t n = 0;
    for (const char *p = r; *p && n + 2 < sizeof line; p++) {
        if (*p == '\r') continue;
        if (*p == '\n') { if (n && line[n - 1] != ' ') { line[n++] = ';'; line[n++] = ' '; } continue; }
        line[n++] = *p;
    }
    while (n && (line[n - 1] == ' ' || line[n - 1] == ';')) n--;
    line[n] = 0;
    if (n > 3 && !strncmp(line + n - 2, "OK", 2)) { n -= 2; while (n && (line[n - 1] == ' ' || line[n - 1] == ';')) n--; line[n] = 0; }
    for (size_t o = 0, part = 1; o < n; o += 150, part++)          /* status lines are short: in pieces */
        say("USB modem: its report on the call%s %.150s", n > 150 ? (part == 1 ? " (1)" : part == 2 ? " (2)" : " (3+)") : ":", line + o);
}

/* send a command and keep the modem's whole answer (for lists and names); "" if it did not answer */
static const char *query(const char *c, int ms) {
    caplen = 0; capbuf[0] = 0; capturing = true;
    cmd(c, USBM_OK, ms);
    capturing = false;
    return capbuf;
}

/* back to command mode and on-hook, whatever the modem was doing */
static void hang_up(void) {
    phase = PH_CMD; to_data = false; to_stream = false; carrier = false;
    usbm_init(&rx);
    pause_ms(1100);
    usbmodem_write("+++", 3);
    pause_ms(1100);
    cmd("ATH0", USBM_OK, 3000);
}

static bool modem_reset(void);
/* ---- for netlink.c (called from the modem task only) ---- */
bool um_cmd(const char *c, int ms) { return cmd(c, USBM_OK, ms); }
void um_hangup(void) { hang_up(); }
/* DreamPi's stop_dial_tone(): end of the tone, escape, on-hook, reset */
void um_stop_tone(void) {
    phase = PH_CMD; usbm_init(&rx);
    usbmodem_write("\0\x10\x03\r\n", 5);
    hang_up();
    if (!gone) modem_reset();
}
bool um_gone(void) { return gone; }
bool um_carrier(void) { return carrier && !gone; }
static void stream_reset(void) { xStreamBufferReset(nlq); }
/* ATA (or ATX1D for XBAND, which calls out): wait for CONNECT, then the data goes to um_read */
bool um_connect(bool originate, int ms) {
    stream_reset();
    to_stream = true; to_data = true; carrier = false;
    usbm_init(&rx);
    bool ok = cmd(originate ? "ATX1D" : "ATA", USBM_CONNECT, ms);
    if (!ok) { to_data = false; to_stream = false; phase = PH_CMD; }
    else say("USB modem: %s", connect_line);
    return ok;
}
/* bytes from the other modem; 0 = nothing within ms, -1 = the call is over */
int um_read(uint8_t *b, size_t cap, int ms) {
    size_t n = xStreamBufferReceive(nlq, b, cap, pdMS_TO_TICKS(ms) + (ms ? 1 : 0));
    if (n) return (int)n;
    ev_t e;
    while (xQueueReceive(evq, &e, 0) == pdTRUE) if (e.what == EV_GONE) gone = true;
    return (gone || !carrier) ? -1 : 0;
}

/* DreamPi's Modem.reset(): ATZ0, AT&F0, ATE0W2 (W2 = CONNECT shows the line speed) */
static bool modem_reset(void) {
    if (!cmd("ATZ0", USBM_OK, 3000)) return false;
    pause_ms(1000);
    cmd("AT&F0", USBM_OK, 2000);
    if (!cmd("ATE0W2", USBM_OK, 2000)) cmd("ATE0", USBM_OK, 2000);
    return true;
}

static void dcnet_done(void) { push(EV_CALL_OVER, 0); }

/* Voice mode on and the line open for the dial tone. Modems differ: the class may be 8 or 8.0, and the 8-bit
   8000 Hz mode is 1 on Conexant, 128 on Rockwell-style chips; the modem's own list (AT+VSM=?) decides, and
   the first command that worked is kept for the next call. */
static bool voice_start(void) {
    if (!cmd("AT+FCLASS=8", USBM_OK, 2000) && !cmd("AT+FCLASS=8.0", USBM_OK, 2000)) return false;
    cmd("AT+VLS=1", USBM_OK, 2000);                       /* a modem without it may still do VTX */
    if (!vsm_cmd[0] || !cmd(vsm_cmd, USBM_OK, 2000)) {
        vsm_cmd[0] = 0;
        char tries[5][24]; int nt = 0;
        if (usbm_vsm_pick(query("AT+VSM=?", 2000), tries[nt], sizeof tries[0])) nt++;
        static const char *const fb[] = { "AT+VSM=1,8000", "AT+VSM=128,8000", "AT+VSM=1,8000,0,0", "AT+VSM=128,8000,0,0" };
        for (size_t i = 0; i < 4 && nt < 5; i++) strlcpy(tries[nt++], fb[i], sizeof tries[0]);
        for (int i = 0; i < nt && !vsm_cmd[0]; i++) {
            if (gone) return false;
            if (cmd(tries[i], USBM_OK, 2000)) strlcpy(vsm_cmd, tries[i], sizeof vsm_cmd);
        }
        if (!vsm_cmd[0]) return false;
        say("USB modem %s: voice mode set with %s", usb_id, vsm_cmd);
    }
    return cmd("AT+VTX", USBM_CONNECT, 3000);
}

/* one round: dial tone, hear the Dreamcast dial, answer, PPP until the call ends */
static void one_call(void) {
    phase = PH_CMD; to_data = false;
    usbm_init(&rx);
    state = "setting up the modem";
    if (!modem_reset() && !gone) {                          /* maybe still in a call or in voice mode */
        usbmodem_write("\0\x10\x03\r\n", 5);
        hang_up();
        if (!modem_reset()) { if (!gone) { state = "the modem does not answer AT commands"; pause_ms(5000); } return; }
    }
    if (gone) return;
    static bool said_voice;
    if (!voice_start()) {
        if (gone) return;
        state = "this modem has no voice mode (needed to hear the Dreamcast dial)";
        if (!said_voice) {
            char who[48], vs[48];
            usbm_first_line(query("AT+GMM", 2000), who, sizeof who);
            usbm_first_line(query("AT+VSM=?", 2000), vs, sizeof vs);
            say("USB modem %s: %s. It said \"%s\" to AT+GMM and \"%s\" to AT+VSM=?; the modem must do voice (AT+FCLASS=8, 8-bit 8000 Hz samples), as Conexant-based modems do",
                usb_id, state, who, vs);
        }
        said_voice = true;
        cmd("ATH0", USBM_OK, 2000);
        pause_ms(10000);
        return;
    }
    said_voice = false;
    phase = PH_VOICE;
    state = "dial tone on, waiting for the Dreamcast to dial";
    static bool said_wait;
    if (!said_wait) say("USB modem: %s", state);
    said_wait = true;

    /* the tone, until the Dreamcast has dialled: like DreamPi, the number is over when no key
       came for 2 s. "*69" on its own (DCNet prefix) keeps the tone on for the number after it. */
    char dial[24]; size_t dn = 0;
    nl_dial_t nd;
    int64_t due = now_ms(), last_key = 0, tone_t0 = now_ms();
    uint32_t key_ms[24];                                 /* when each key came, after the tone started */
    for (;;) {
        if (now_ms() >= due) {
            if (usbmodem_write(tone, sizeof tone) != sizeof tone) pause_ms(100);
            due += 100;
            if (now_ms() - due > 500) due = now_ms();
        }
        if (dn && now_ms() - last_key > 2000) {
            dial[dn] = 0;
            nd = nl_classify(dial, netlink_servers());
            if (nd.mode == NL_DCNET_PREFIX) { prefix_ms = now_ms(); say("USB modem: *69 heard (DCNet prefix)"); dn = 0; continue; }
            if (nd.mode == NL_IDLE) { dn = 0; continue; }                   /* *70 (call waiting off) and the like */
            break;
        }
        if (!dn && netlink_idle_poll()) return;          /* an XBAND call came in over the network */
        ev_t e;
        if (!wait_ev(&e, 10)) continue;
        if (e.what == EV_GONE) { gone = true; return; }
        if (e.what == EV_DIGIT && dn < sizeof dial - 1) { key_ms[dn] = (uint32_t)(now_ms() - tone_t0); dial[dn++] = (char)e.val; last_key = now_ms(); }
    }
    int64_t heard = now_ms();
    {   /* KallistiOS programs (dccheck, openMenu) often lose the first key: when each one came shows
           whether it is the first one under the tone, or keys split or merged */
        char kl[200]; size_t o = 0;
        for (size_t i = 0; i < dn && o < sizeof kl - 16; i++)
            o += (size_t)snprintf(kl + o, sizeof kl - o, i ? " %c+%lu" : "%c", dial[i], (unsigned long)(i ? key_ms[i] - key_ms[i - 1] : 0));
        say("USB modem: keys heard %s (ms after the key before; the dial tone was on %lu s before the first)", kl,
            (unsigned long)(dn ? key_ms[0] / 1000 : 0));
    }
    cnt.calls++; strlcpy(cnt.dial, dial, sizeof cnt.dial); said_wait = false;
    if (nd.mode != NL_PPP && nd.mode != NL_CAPCOM) {             /* Netlink, game server, XBAND */
        prefix_ms = -100000;
        say("USB modem: %s dialled: %s", dial, netlink_mode_name(nd.mode));
        state = "in a Netlink call";
        netlink_run(&nd);
        to_stream = false;
        state = "hanging up";
        if (!gone) hang_up();
        return;
    }
    bool capcom = nd.mode == NL_CAPCOM;
    char number[24];
    via_dcnet = !capcom && dcnet_wanted(dcnet_mode(), dial, now_ms() - prefix_ms < 10000, number, sizeof number);
    prefix_ms = -100000;
    say("USB modem: the Dreamcast dialled %s; answering%s", dial, via_dcnet ? " (DCNet)" : capcom ? " (Capcom matching: PPP)" : " in 8 s");
    dial_note(dial);
    state = "the Dreamcast is dialling";
    phase = PH_CMD;
    usbm_init(&rx);
    usbmodem_write("\0\x10\x03\r\n", 5);                    /* end of the tone */
    hang_up();
    if (gone) return;
    modem_reset();
    while (!via_dcnet && !capcom && now_ms() - heard < 8000) pause_ms(50);   /* DreamPi waits 8 s for PPP only */

    state = "answering";
    bool plain = plain_next && !via_dcnet && cmd("AT\\N0", USBM_OK, 2000);
    plain_next = false;
    if (plain) say("USB modem: the last call brought no data; answering this one without error correction");
    if (gone) return;
    call_in = 0; call_nc = false;
    to_data = true;
    int64_t t_ata = now_ms();
    if (!cmd("ATA", USBM_CONNECT, 60000)) {
        to_data = false;
        if (gone) return;
        cnt.failed++;
        say("USB modem: the two modems did not connect (no CONNECT after ATA)");
        hang_up();
        return;
    }
    cnt.answered++;
    if (via_dcnet) {
        say("USB modem: answered, %s; passing the call to DCNet", connect_line);
        if (!dcnet_call(number, usbmodem_write, dcnet_done)) { via_dcnet = false; hang_up(); return; }
    } else {
        say("USB modem: answered, %s after %d s of training; starting PPP", connect_line, (int)((now_ms() - t_ata) / 1000));
        if (!ppp_modem_call_start(capcom)) {
            say("USB modem: PPP could not start (is Internet over serial switched off on the page?)");
            hang_up();
            return;
        }
    }
    state = "in a call";
    int64_t t0 = now_ms();
    uint32_t out0 = cnt.bytes_out;
    for (;;) {
        ev_t e;
        if (!wait_ev(&e, 500)) {
            if (!via_dcnet && !ppp_srv_up() && now_ms() - t0 > 90000) { say("USB modem: connected but no PPP from the Dreamcast in 90 s; hanging up"); break; }
            continue;
        }
        if (e.what == EV_GONE) { gone = true; say("USB modem: unplugged during the call"); break; }
        if (e.what == EV_CALL_OVER) { if (!via_dcnet) say("USB modem: the Dreamcast ended the call"); break; }
        if (e.what == EV_RESP && e.val == USBM_NO_CARRIER) { say("USB modem: the line dropped (NO CARRIER)"); break; }
    }
    uint32_t got = usbm_call_bytes(call_in, call_nc);
    int secs = (int)((now_ms() - t0) / 1000);
    if (via_dcnet) { dcnet_hangup(); while (dcnet_active()) pause_ms(50); via_dcnet = false; }
    else { ppp_modem_call_end(); plain_next = usbm_plain_next(got, (uint32_t)secs, plain); }
    state = "hanging up";
    say("USB modem: the call lasted %d s, %lu bytes from the Dreamcast, %lu to it", secs,
        (unsigned long)got, (unsigned long)(cnt.bytes_out - out0));
    if (!gone) { hang_up(); call_report(); }
}

static void modem_task(void *arg) {
    (void)arg;
    cdc_acm_host_device_config_t cfg = {
        .connection_timeout_ms = 3000, .out_buffer_size = 1024, .in_buffer_size = 1024,
        .event_cb = event_cb, .data_cb = data_cb,
    };
    for (;;) {
        cdc_acm_dev_hdl_t h = NULL;
        uint16_t vid, pid;
        /* only devices that are not a DC-PicoLink cable (usbport.c takes those): "any" would
           open the cable's own serial interface as a modem */
        if (!usbport_next_other(&vid, &pid, UINT32_MAX)) continue;
        snprintf(usb_id, sizeof usb_id, "%04x:%04x", vid, pid);
        /* with a cable on the port too (through a hub) the modem's status endpoint stays closed: the
           ESP32's USB host has 8 channels, hub 2 + cable 3 + modem 3 without it. The end of a call
           is then seen from NO CARRIER and PPP, not the carrier line. */
        /* The cable can turn up while this runs (both plugged in at start): the cable flag is read
           again for every try, and a modem opened with its status endpoint just before the cable
           took its channels is closed and opened again without it. */
        esp_err_t oe = ESP_FAIL;
        int opened = 0;
        opening = true;
        /* Interface 0 is the normal place for a CDC-ACM modem. Composite modems and serial chips with
           a vendor interface have the AT port elsewhere: every interface that can be opened is tried
           in turn, and the one that answers AT is the modem. */
        for (uint8_t intf = 0; intf < 8 && !h; intf++) {
            esp_err_t e = ESP_FAIL;
            for (int t = 0; t < (intf ? 1 : 4); t++) {
                if (t) pause_ms(700);
                cfg.no_notification = usbport_cable();
                e = cdc_acm_host_open(vid, pid, intf, &cfg, &h);
                if (e != ESP_OK) { h = NULL; continue; }
                if (yielding) { cdc_acm_host_close(h); h = NULL; break; }        /* the cable needs the channels: offered again after it */
                if (!cfg.no_notification && usbport_cable()) { cdc_acm_host_close(h); h = NULL; e = ESP_FAIL; continue; }
                break;
            }
            if (yielding) break;
            if (intf == 0 || e != ESP_ERR_NOT_FOUND) oe = e;
            if (e != ESP_OK || !h) { h = NULL; continue; }
            opened++;
            /* does it answer AT? (a stuck modem gets a second try) */
            xSemaphoreTake(devlk, portMAX_DELAY); dev = h; xSemaphoreGive(devlk);
            phase = PH_CMD; gone = false; usbm_init(&rx); xQueueReset(evq);
            /* A modem keeps its state over a restart of the box (it stays powered by USB): the box's dial
               tone has it in voice transmit (AT+VTX) between calls, so after every update it took "AT" for
               sound and the box called it "not a usable modem" until it was unplugged (2026-12-17). Back to
               commands first: DTR off and on (hangs up a data call), the end of a voice stream (DLE ETX)
               and of voice receive (DLE !), and as the last try the +++ escape with its quiet times. */
            cdc_acm_host_set_control_line_state(h, false, false);
            pause_ms(300);
            cdc_acm_host_set_control_line_state(h, true, true);
            usbmodem_write(USBM_WAKE, sizeof USBM_WAKE - 1);
            pause_ms(300);
            bool at = cmd("AT", USBM_OK, 1500) || cmd("AT", USBM_OK, 2500);
            if (!at) {
                pause_ms(1200); usbmodem_write("+++", 3); pause_ms(1200);
                at = cmd("AT", USBM_OK, 2500);
                if (at) say("USB modem %s: answered after the +++ escape (it was still in a call)", usb_id);
            }
            if (!at) {
                xSemaphoreTake(devlk, portMAX_DELAY); dev = NULL; xSemaphoreGive(devlk);
                cdc_acm_host_close(h); h = NULL;
                if (intf == 0) oe = ESP_ERR_TIMEOUT;
                continue;
            }
            usb_intf = intf;
        }
        opening = false;
        if (yielding && !h) {
            yielding = false;
            say("USB modem %s: waits until the DC-PicoLink cable is open, then opens next to it", usb_id);
            state = "reopening next to the cable";
            continue;
        }
        if (!h) {
            if (usbport_cable()) {
                char bus[80];
                usbport_bus_text(bus, sizeof bus);
                say("USB: modem %s does not fit next to the DC-PicoLink cable (%s): the ESP32's USB host has 8 channels, each hub takes 2, the cable 3, the modem 3. On the bus: %s", usb_id,
                    oe == ESP_ERR_NOT_SUPPORTED ? "no channel left" : esp_err_to_name(oe), bus);
            }
            else if (opened)
                say("USB: device %s opened (%d USB interface%s) but none answered AT; it is not a modem, or it needs a driver this firmware does not have", usb_id, opened, opened == 1 ? "" : "s");
            else
                say("USB: device %s is plugged in but has no serial (CDC-ACM or bulk) interface this firmware can open (%s)", usb_id, esp_err_to_name(oe));
            state = usbport_cable() ? "plugged in, but no USB channels left next to the cable" : "a USB device is plugged in, but not a usable modem";
            continue;
        }
        present = true; gone = false;
        xQueueReset(evq);
        vsm_cmd[0] = 0;
        {   /* who is it: shows in the log, for a modem that does not work */
            char mk[40], md[40];
            usbm_first_line(query("AT+GMI", 1500), mk, sizeof mk);
            usbm_first_line(query("AT+GMM", 1500), md, sizeof md);
            if (mk[0] || md[0]) say("USB modem %s says it is: %s %s (USB interface %u)", usb_id, mk, md, (unsigned)usb_intf);
        }
        say("USB modem %s plugged in%s", usb_id, cfg.no_notification ? " (next to the DC-PicoLink cable: without its status endpoint, to fit the USB host's 8 channels)" : "");
        while (!gone) one_call();
        present = false;
        ppp_modem_call_end();
        xSemaphoreTake(devlk, portMAX_DELAY); dev = NULL; xSemaphoreGive(devlk);
        cdc_acm_host_close(h);
        if (yielding) {
            say("USB modem: closed for a moment so the DC-PicoLink cable fits next to it (8 USB host channels); it opens again without its status endpoint");
            state = "reopening next to the cable";
            yielding = false;
        } else {
            say("USB modem unplugged");
            state = "no modem plugged in";
        }
    }
}


size_t usbmodem_info_json(char *out, size_t cap) {
    return (size_t)snprintf(out, cap,
        "{\"built\":true,\"present\":%s,\"id\":\"%s\",\"state\":\"%s\",\"calls\":%lu,\"answered\":%lu,\"failed\":%lu,"
        "\"bytes_in\":%lu,\"bytes_out\":%lu,\"dialled\":\"%s\",\"dcnet\":%s,\"rate\":%lu}",
        present ? "true" : "false", present ? usb_id : "", state, (unsigned long)cnt.calls, (unsigned long)cnt.answered,
        (unsigned long)cnt.failed, (unsigned long)cnt.bytes_in, (unsigned long)cnt.bytes_out, cnt.dial, via_dcnet ? "true" : "false", (unsigned long)(carrier ? usbm_rate(connect_line) : 0));
}

void usbmodem_start(void) {
    evq = xQueueCreate(16, sizeof(ev_t));
    nlq = xStreamBufferCreate(4096, 1);
    devlk = xSemaphoreCreateMutex();
    for (int i = 0; i < USBM_TONE_N; i++) {                  /* sin(2 pi k/800) for the two tones of sample i */
        int16_t a = (int16_t)lrintf(sinf(2.0f * (float)M_PI * (float)((i * 35) % USBM_TONE_N) / USBM_TONE_N) * 32767.0f);
        int16_t b = (int16_t)lrintf(sinf(2.0f * (float)M_PI * (float)((i * 44) % USBM_TONE_N) / USBM_TONE_N) * 32767.0f);
        int v = 128 + (a * 40 + b * 40) / 32767;
        tone[i] = (uint8_t)(v == USBM_DLE ? USBM_DLE + 1 : v);
    }
    char why[120];
    /* started first thing (main.c), while internal DMA memory is still free */
    if (!usbport_start(why, sizeof why)) { say("USB port: %s; port off", why); state = "USB host failed to start"; return; }
    const cdc_acm_host_driver_config_t dc = { .driver_task_stack_size = 6144, .driver_task_priority = 9, .xCoreID = 0 };
    if (cdc_acm_host_install(&dc) != ESP_OK) { say("USB modem port: the modem driver could not start; port off"); state = "modem driver failed to start"; return; }
    /* internal stack: it opens TCP connections (lwIP asserts in tcp_isn otherwise) */
    xTaskCreate(modem_task, "usbmodem", 4096, NULL, 5, NULL);
    say("USB port: on (a modem or a DC-PicoLink cable can be plugged in, also through a hub; the console is on UART0)");
    ESP_LOGI(TAG, "USB host started");
}

#else
size_t usbmodem_write(const void *data, size_t len) { (void)data; (void)len; return 0; }
bool um_cmd(const char *c, int ms) { (void)c; (void)ms; return false; }
bool um_connect(bool originate, int ms) { (void)originate; (void)ms; return false; }
int um_read(uint8_t *b, size_t cap, int ms) { (void)b; (void)cap; (void)ms; return -1; }
bool um_carrier(void) { return false; }
bool um_gone(void) { return true; }
void um_hangup(void) { }
void um_stop_tone(void) { }
void usbmodem_call_over(void) { }
size_t usbmodem_info_json(char *out, size_t cap) { return (size_t)snprintf(out, cap, "{\"built\":false}"); }
void usbmodem_start(void) { }
#endif
