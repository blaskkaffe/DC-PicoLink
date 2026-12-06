/* V.8 negotiation test: answer and call over the line model with hybrid echo.
 * usage: test_v8 [caller_mods] [answer_mods] [snr_db] [echo_db]
 * mods: bit 1 = V.34, 2 = V.32bis, 4 = V.22bis (e.g. 7 = all) */
#include "../lib/v8.h"
#include "channel.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static long now;
static void st(void *u, v8_state_t s, int sel)
{
    printf("  %7.3f s  %-6s -> %s%s%s\n", now / 8000.0, (const char *)u, v8_state_name(s),
           s == V8_DONE ? " selected " : "", s == V8_DONE ? v8_mod_name(sel) : "");
}

int main(int argc, char **argv)
{
    int cm = argc > 1 ? atoi(argv[1]) : 7, am = argc > 2 ? atoi(argv[2]) : 6;
    float snr = argc > 3 ? atof(argv[3]) : 35, echo_db = argc > 4 ? atof(argv[4]) : -10;
    v8_t a, c;
    v8_config_t ac = { .role = V8_ANSWER, .modulations = am, .tx_dbfs = -12, .lapm = true, .status = st, .user = "answer" };
    v8_config_t cc = { .role = V8_CALL, .modulations = cm, .tx_dbfs = -12, .lapm = true, .status = st, .user = "call" };
    v8_init(&a, &ac); v8_init(&c, &cc);
    v8_start(&a); v8_start(&c);
    channel_t up, down;
    channel_init(&up, 3, snr, 80, 200, 5);
    channel_init(&down, 3, snr, -80, 200, 6);
    float eg = powf(10.0f, echo_db / 20.0f);
    int16_t atx[40] = { 0 }, ctx[40] = { 0 }, arx[40], crx[40];
    float fa[40], fc[40];
    for (now = 0; now < 8000 * 15; now += 40) {
        channel_run(&down, atx, fc, 40);
        channel_run(&up, ctx, fa, 40);
        for (int i = 0; i < 40; i++) { arx[i] = dsp_sat16(fa[i] + eg * atx[i]); crx[i] = dsp_sat16(fc[i] + eg * ctx[i]); }
        v8_process(&a, arx, atx, 40);
        v8_process(&c, crx, ctx, 40);
        if ((a.state == V8_DONE || a.state >= V8_NO_V8) && (c.state == V8_DONE || c.state >= V8_NO_V8)) break;
    }
    int want = 0, common = cm & am;
    if (common & V8_MOD_V34) want = V8_MOD_V34; else if (common & V8_MOD_V32) want = V8_MOD_V32; else if (common & V8_MOD_V22) want = V8_MOD_V22;
    bool ok = want ? (a.state == V8_DONE && c.state == V8_DONE && a.selected == want && c.selected == want)
                   : (a.state != V8_DONE && c.state != V8_DONE);   /* nothing in common: both must give up */
    printf("answer %s (%s), call %s (%s), expected %s: %s\n", v8_state_name(a.state), v8_mod_name(a.selected),
           v8_state_name(c.state), v8_mod_name(c.selected), v8_mod_name(want), ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
