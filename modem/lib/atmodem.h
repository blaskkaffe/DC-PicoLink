/*
 * dcmodem - the AT command side of the USB modem: what a host (DreamPi's dreampi.py, or
 * DC-PicoLink's ESP32 with its USB host port, esp32/main/usbmodem.c) sees on the serial port.
 *
 * It behaves like the Conexant voice modems DreamPi is used with, for the commands those two
 * send, and drives the line (lib/linectl.h with host_control) the way a real modem would:
 *   ATZ0 / AT&F0 / ATE0W2           reset, no echo, CONNECT shows the line rate
 *   AT+FCLASS=8, AT+VLS=1           voice mode, "off-hook"
 *   AT+VSM=? / AT+VSM=1,8000        8-bit unsigned PCM at 8000 Hz
 *   AT+VTX                          CONNECT; the host streams the dial tone; each digit the
 *                                   Dreamcast dials comes back as DLE + digit; DLE ETX ends it
 *   ATA                             answer: CONNECT <rate>, then data until NO CARRIER
 *   +++ (1 s guard), ATH0, ATO      escape, hang up, back online
 *   AT+MS=<mod>[,<auto>[,<min>[,<max>]]]   modulation and rates offered: V22, V22B, V32, V32B,
 *                                   V34; auto=1 also allows the slower ones (taken over on-hook)
 *   DTR off for S25 (2 s)           hang up (&D2). Not at once: dreampi.py closes the port
 *                                   after CONNECT and pppd opens it again
 *   DCD                             on while connected (for pppd)
 * Every other basic command is accepted and ignored (OK), unknown extended commands give ERROR.
 *
 * Single-threaded: call everything from one core. Line events come in through
 * atm_line_event() (queue them if the line runs on another core).
 */
#ifndef DCM_ATMODEM_H
#define DCM_ATMODEM_H

#include "linectl.h"

typedef struct {
    void (*write)(void *user, const uint8_t *p, size_t n);   /* to the host */
    void (*set_dcd)(void *user, bool on);                    /* optional */
    size_t (*room)(void *user);                              /* optional: bytes the host side can take now;
                                                                received data waits in the line FIFO meanwhile */
    const char *(*info)(void *user, int n);                  /* optional: text for ATIn, n >= 1 (status, log) */
    void *user;
} atm_io_t;

typedef enum { ATM_CMD = 0, ATM_VTX, ATM_ANSWERING, ATM_DATA, ATM_ONLINE_CMD } atm_mode_t;

typedef struct {
    atm_io_t io;
    line_t *line;
    atm_mode_t mode;
    char buf[160];
    int n;
    bool echo, verbose, quiet;
    int fclass;                 /* 0 data, 8 voice */
    int vsm;                    /* voice sample format */
    uint8_t s[40];              /* S registers */
    bool dtr;
    uint32_t dtr_low_at;        /* when DTR went off */
    bool vtx_dle;               /* VTX: the last host byte was DLE */
    bool call;                  /* a data call is up (connected, maybe in online command mode) */
    int rate;
    uint32_t now;               /* ms */
    uint32_t answer_at;         /* ATA started */
    uint32_t last_host;         /* last byte from the host in data mode */
    int plus;                   /* '+' seen after a guard time */
    uint32_t plus_at;
    char ident[48];
    char ms[64];                /* the last AT+MS setting, for AT+MS? */
} atm_t;

void atm_init(atm_t *a, line_t *line, const atm_io_t *io, const char *ident);
/* Bytes from the host. Returns how many were taken: in data and voice mode only as many as the
 * line can hold, the rest must be offered again later (that is the USB flow control). */
size_t atm_host_input(atm_t *a, const uint8_t *p, size_t n, uint32_t now_ms);
/* Moves received data to the host and runs the timers; call often (every ms or so). */
void atm_poll(atm_t *a, uint32_t now_ms);
void atm_line_event(atm_t *a, line_event_t ev, int arg, const char *str);
void atm_set_dtr(atm_t *a, bool dtr);

#endif
