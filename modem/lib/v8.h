/*
 * dcmodem - ITU-T V.8 start-up negotiation (Milestone 3 groundwork; V.34 can
 * only be reached through V.8).
 *
 *   answer: ANSam (2100 Hz, 15 Hz AM) ... | JM JM JM ... | 75 ms | -> modulation
 *   call:   (waits for ANSam)   CM CM CM ...       | CJ   | 75 ms | -> modulation
 *
 * Messages are V.21 FSK at 300 bit/s (caller on channel 1, answerer on
 * channel 2): ten ones, the sync octet 0xE0, then start/stop-framed octets.
 * CJ is three zero octets. Formats follow spandsp's v8.c (verified reference).
 *
 * If the caller never sends CM, the answerer's ANSam has simply served as the
 * V.25 answer tone and the line controller continues with automode.
 */
#ifndef DCM_V8_H
#define DCM_V8_H

#include "fsk.h"
#include "tones.h"

/* modulation modes we can offer / select */
#define V8_MOD_V34  0x01
#define V8_MOD_V32  0x02      /* V.32 / V.32bis */
#define V8_MOD_V22  0x04      /* V.22 / V.22bis */

typedef enum { V8_ANSWER = 0, V8_CALL = 1 } v8_role_t;

typedef enum {
    V8_IDLE = 0,
    V8_A_ANSAM,       /* answer: sending ANSam, listening for CM */
    V8_A_GAP,         /* answer: 75 ms silence before JM */
    V8_A_JM,          /* answer: sending JM until CJ */
    V8_C_WAIT_ANSAM,  /* call: silent, waiting for ANSam */
    V8_C_CM,          /* call: sending CM until two identical JMs */
    V8_C_CJ,          /* call: sending CJ */
    V8_FINAL_GAP,     /* both: 75 ms silence, then the selected modulation starts */
    V8_DONE,
    V8_NO_V8,         /* answer: no CM during ANSam (caller is not V.8 capable) */
    V8_FAILED
} v8_state_t;

typedef void (*v8_status_fn)(void *user, v8_state_t state, int selected);

typedef struct {
    v8_role_t role;
    int modulations;          /* V8_MOD_* we support */
    float tx_dbfs;
    int ansam_ms;             /* answer: how long to send ANSam waiting for CM (default 5000) */
    bool lapm;                /* advertise V.42 LAPM in the protocols octet */
    v8_status_fn status;
    void *user;
} v8_config_t;

typedef struct {
    v8_config_t cfg;
    v8_state_t state;
    long t;                   /* samples in state */
    int selected;             /* V8_MOD_* chosen, 0 if none */
    int far_modulations;

    /* transmit: bit queue of framed octets */
    uint8_t txq[64];
    int txq_len, txq_bit;     /* in bits */
    fsk_tx_t fsk_tx;
    bool fsk_on;
    bool cj_queued;
    uint32_t am_ph, car_ph;   /* ANSam */
    float ansam_amp;

    /* receive */
    fsk_rx_t fsk_rx;
    tonedet_t ansdet;
    uint32_t bs;              /* last 20 bits, newest in bit 19 */
    bool synced;
    int bit_cnt;
    uint8_t msg[16], last_msg[16];
    int msg_len, last_len;
    int same_count;
    int zero_count;
    bool got_cj;
} v8_t;

void v8_init(v8_t *v, const v8_config_t *cfg);
void v8_start(v8_t *v);
void v8_process(v8_t *v, const int16_t *rx, int16_t *tx, int n);
const char *v8_state_name(v8_state_t s);
const char *v8_mod_name(int mod);

#endif
