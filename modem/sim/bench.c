/* Measures modem CPU time per second of audio (answer modem in data mode, worst case). */
#include "../lib/linectl.h"
#include <stdio.h>
#include <time.h>

int main(void)
{
    v22_t a, c;
    v22_config_t ca = { .role = V22_ANSWER, .max_rate = 2400, .tx_dbfs = -10 };
    v22_config_t cc = { .role = V22_CALL, .max_rate = 2400, .tx_dbfs = -10 };
    v22_init(&a, &ca);
    v22_init(&c, &cc);
    v22_start(&a);
    v22_start(&c);
    int16_t at[40] = { 0 }, ct[40] = { 0 }, ar[40], cr[40];
    /* run the handshake first */
    for (int i = 0; i < 8000 * 6 / 40; i++) {
        for (int k = 0; k < 40; k++) { ar[k] = ct[k] / 2; cr[k] = at[k] / 2; }
        v22_process(&a, ar, at, 40);
        v22_process(&c, cr, ct, 40);
    }
    const int secs = 60;
    clock_t t0 = clock();
    for (int i = 0; i < 8000 * secs / 40; i++) {
        for (int k = 0; k < 40; k++) ar[k] = ct[k] / 2;
        v22_process(&a, ar, at, 40);
        for (int k = 0; k < 40; k++) ct[k] = at[k];     /* keep a signal present */
    }
    double cpu = (double)(clock() - t0) / CLOCKS_PER_SEC;
    printf("V.22bis answer modem (%s): %.1f ms CPU per second of audio on this host (%.2f%% of one core)\n",
           v22_state_name(a.state), cpu * 1000.0 / secs, cpu * 100.0 / secs);

    /* V.32bis at 14400, both directions active, echo canceller running */
    v32_t a2, c2;
    v32_config_t a32 = { .role = V32_ANSWER, .rates = V32_RATE_ALL, .tx_dbfs = -10, .echo_bulk = -1 };
    v32_config_t c32 = { .role = V32_CALL, .rates = V32_RATE_ALL, .tx_dbfs = -10, .echo_bulk = -1 };
    v32_init(&a2, &a32); v32_init(&c2, &c32);
    v32_start(&a2); v32_start(&c2);
    for (int k = 0; k < 40; k++) at[k] = ct[k] = 0;
    for (int i = 0; i < 8000 * 6 / 40 && a2.state != V32_DATA; i++) {
        for (int k = 0; k < 40; k++) { ar[k] = ct[k] / 2 + at[k] / 8; cr[k] = at[k] / 2 + ct[k] / 8; }
        v32_process(&a2, ar, at, 40);
        v32_process(&c2, cr, ct, 40);
    }
    t0 = clock();
    for (int i = 0; i < 8000 * secs / 40; i++) {
        for (int k = 0; k < 40; k++) ar[k] = ct[k] / 2 + at[k] / 8;
        v32_process(&a2, ar, at, 40);
        for (int k = 0; k < 40; k++) cr[k] = at[k] / 2 + ct[k] / 8;
        v32_process(&c2, cr, ct, 40);
    }
    cpu = (double)(clock() - t0) / CLOCKS_PER_SEC / 2;      /* per modem */
    printf("V.32bis answer modem (%s %d): %.1f ms CPU per second of audio on this host (%.2f%% of one core)\n",
           v32_state_name(a2.state), a2.rate, cpu * 1000.0 / secs, cpu * 100.0 / secs);
    return 0;
}
