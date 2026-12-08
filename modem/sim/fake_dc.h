/* Fake Dreamcast for the simulations: lifts the line, waits for dial tone, dials (DTMF, pulse or
 * blind), then runs its modem (V.32bis by default, V.22bis, optionally V.8 first) and sends a
 * payload; it hangs up once the payload has come back. */
#ifndef DCM_FAKE_DC_H
#define DCM_FAKE_DC_H
#include "../lib/linectl.h"

typedef enum { DC_IDLE, DC_WAIT_DIALTONE, DC_DIAL, DC_MODEM, DC_DONE } dc_state_t;

typedef struct {
    dc_state_t st;
    int mode;                 /* 0 dtmf, 1 pulse, 2 blind */
    const char *number;
    int digit, phase, t;
    bool offhook;
    tonedet_t dt;
    tonegen_t gen;
    v22_t m;
    v32_t m32;
    bool use32;
    bool use_v8, v8_done;
    v8_t v8;
    async_tx_t atx;
    async_rx_t arx;
    const char *payload;
    int sent;
    char got[4096];
    int ngot;
    int connected_rate;
    int hold_ms;              /* hang up no earlier than this long after the modem started (default 1000) */
    float dial_dbfs;          /* DTMF level per tone (default -8) */
    float dt_ratio;           /* dial tone: share of the power at the detector frequency (default 0.6) */
} dc_t;

extern long dc_now;           /* sample clock for the log lines, set by the test */
void dc_init(dc_t *d, int mode, bool use32, bool use_v8);
void dc_run(dc_t *d, const int16_t *rx, int16_t *tx, int n);
bool dc_in_data(dc_t *d);
#endif
