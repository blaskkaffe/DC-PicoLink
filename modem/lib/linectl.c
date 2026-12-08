#include "linectl.h"
#include <string.h>

#define MS(x) dsp_ms_to_samples(x)

const char *line_state_name(line_state_t s)
{
    static const char *n[] = { "ONHOOK", "DIALTONE", "DIALING", "RINGBACK", "ANSWER_DELAY",
                               "ANSWER_TONE", "TRAINING", "DATA", "DISCONNECTED" };
    return (unsigned)s < sizeof(n) / sizeof(n[0]) ? n[s] : "?";
}

void line_config_defaults(line_config_t *c)
{
    memset(c, 0, sizeof(*c));
    c->region = DIALTONE_EU;
    c->tone_dbfs = -13.0f;
    c->tx_dbfs = -12.0f;
    c->max_rate = 2400;
    c->v32_enable = true;
    c->v32_rates = V32_RATE_ALL;
    c->v22_enable = true;
    c->v34_enable = false;
    c->v34_min_rate = 2400;
    c->v34_max_rate = 33600;
    c->echo_bulk = -1;
    c->v32_ac_timeout_ms = 3000;
    c->v8_enable = false;
    c->digit_timeout_ms = 2000;
    c->max_digits = 0;
    c->blind_answer_ms = 6000;
    c->ringback_ms = 1000;
    c->answer_silence_ms = 300;
    c->ans_tone_ms = 3300;
    c->carrier_loss_ms = 1500;
    c->disconnect_break_ms = 600;
}

static void emit(line_t *l, line_event_t ev, int arg, const char *str)
{
    if (l->cfg.event) l->cfg.event(l->cfg.user, ev, arg, str);
}

static void set_state(line_t *l, line_state_t s)
{
    l->state = s;
    l->t = 0;
    emit(l, LEV_STATE, (int)s, line_state_name(s));
}

/* ---------------- modem glue ---------------- */

static int glue_get_byte(void *u)
{
    line_t *l = u;
    if (l->state != LINE_DATA) return -1;
    return spsc_get(&l->to_dc);
}

static void glue_put_byte(void *u, uint8_t b)
{
    line_t *l = u;
    if (!spsc_put(&l->from_dc, b)) l->overruns++;
}

static int glue_get_bit(void *u) { return async_tx_bit(&((line_t *)u)->atx); }
static void glue_put_bit(void *u, int b) { async_rx_bit(&((line_t *)u)->arx, b); }

static void glue_status(void *u, v22_state_t s, int rate)
{
    line_t *l = u;
    if (s == V22_DATA && l->state == LINE_TRAINING) {
        set_state(l, LINE_DATA);
        emit(l, LEV_CONNECT, rate, "V.22bis");
    } else if (s == V22_FAILED && (l->state == LINE_TRAINING || l->state == LINE_DATA)) {
        l->host_hangup = true;              /* handled in line_process */
    }
}

static void glue_status32(void *u, v32_state_t s, int rate)
{
    line_t *l = u;
    if (s == V32_DATA && l->state == LINE_TRAINING) {
        set_state(l, LINE_DATA);
        emit(l, LEV_CONNECT, rate, "V.32bis");
    } else if (s == V32_FAILED) {
        l->v32_failed = true;                /* handled in line_process (fallback or hang up) */
    } else {
        l->v32_prev = s;
    }
}

static void glue_status34(void *u, v34_state_t s, int rate)
{
    line_t *l = u;
    if (s == V34_DATA && l->state == LINE_TRAINING) {
        set_state(l, LINE_DATA);
        emit(l, LEV_CONNECT, rate, "V.34");
    } else if (s == V34_FAILED) {
        l->host_hangup = true;              /* handled in line_process */
    }
}

static void glue_log34(void *u, const char *msg)
{
    line_t *l = u;
    emit(l, LEV_STATE, (int)l->state, msg);
}

int line_rate(const line_t *l)
{
    if (l->state != LINE_DATA) return 0;
    return l->modulation == 34 ? l->v34.rate : l->modulation == 32 ? l->v32.rate : l->modem.rate;
}

/* ---------------- call control ---------------- */

static bool in_call(line_state_t s)
{
    return s == LINE_ANSWER_DELAY || s == LINE_ANSWER_TONE || s == LINE_TRAINING || s == LINE_DATA;
}

static void start_call(line_t *l)
{
    l->ndigits = 0;
    l->number[0] = 0;
    l->since_digit = 0;
    l->pulse_count = 0;
    l->carrier_lost = 0;
    l->host_hangup = false;
    dtmf_rx_init(&l->dtmf);
    biquad_highpass(&l->dtmf_hp[0], 600.0f, 0.5412f);            /* Butterworth, 4th order */
    biquad_highpass(&l->dtmf_hp[1], 600.0f, 1.3066f);
    tonegen_dialtone(&l->tone, l->cfg.region, l->cfg.tone_dbfs);
    set_state(l, LINE_DIALTONE);
}

static void end_call(line_t *l, bool signal_disconnect)
{
    v22_stop(&l->modem);
    v32_stop(&l->v32);
    v34_stop(&l->v34);
    l->modulation = 0;
    while (spsc_get(&l->to_dc) >= 0) { }   /* we are the consumer of this FIFO */
    if (signal_disconnect) {
        emit(l, LEV_NO_CARRIER, 0, NULL);
        if (l->cfg.line_feed && l->cfg.disconnect_break_ms > 0) {
            l->cfg.line_feed(l->cfg.user, false);
            l->feed_off = MS(l->cfg.disconnect_break_ms);
        }
        set_state(l, LINE_DISCONNECTED);
    }
}

static void add_digit(line_t *l, char d)
{
    if (l->ndigits < LINE_MAX_NUMBER) {
        l->number[l->ndigits++] = d;
        l->number[l->ndigits] = 0;
    }
    l->since_digit = 0;
    emit(l, LEV_DIGIT, d, NULL);
    if (l->state == LINE_DIALTONE) set_state(l, LINE_DIALING);
}

static void number_complete(line_t *l)
{
    emit(l, LEV_DIALED, l->ndigits, l->number);
    tonegen_ringback(&l->tone, l->cfg.region, l->cfg.tone_dbfs);
    set_state(l, l->cfg.ringback_ms > 0 ? LINE_RINGBACK : LINE_ANSWER_DELAY);
}

/* Hook handling: debounce, hang-up detection, pulse (rotary) dialling. */
static void process_hook(line_t *l, bool raw, int n)
{
    if (raw == l->hook_raw_last) l->hook_stable += n;
    else { l->hook_stable = n; l->hook_raw_last = raw; }
    if (l->feed_off > 0) return;                 /* no loop current: hook state meaningless */
    if (l->hook_stable < MS(10)) return;         /* debounce */

    if (!l->offhook && raw) {                    /* make */
        l->offhook = true;
        if (l->in_break) {
            /* end of a short break: a dial pulse if 20..150 ms */
            if (l->break_len >= MS(20) && l->break_len <= MS(150) &&
                (l->state == LINE_DIALTONE || l->state == LINE_DIALING))
                l->pulse_count++;
            l->in_break = false;
        } else {
            emit(l, LEV_OFFHOOK, 0, NULL);
            start_call(l);
        }
        l->make_len = 0;
    } else if (l->offhook && !raw) {             /* break */
        l->offhook = false;
        l->in_break = true;
        l->break_len = 0;
    }

    if (l->in_break) {
        l->break_len += n;
        if (l->break_len > MS(400)) {           /* hung up */
            l->in_break = false;
            l->pulse_count = 0;
            if (l->state != LINE_ONHOOK) {
                bool was = in_call(l->state);
                end_call(l, false);
                if (was && l->cfg.host_control) emit(l, LEV_NO_CARRIER, 0, NULL);
                emit(l, LEV_ONHOOK, 0, NULL);
                set_state(l, LINE_ONHOOK);
            }
        }
    } else if (l->offhook) {
        l->make_len += n;
        if (l->pulse_count > 0 && l->make_len > MS(250)) {   /* inter-digit pause */
            add_digit(l, l->pulse_count >= 10 ? '0' : (char)('0' + l->pulse_count));
            l->pulse_count = 0;
        }
    }
}

static void modem_setup(line_t *l)
{
    const line_config_t *cfg = &l->cfg;
    async_tx_init(&l->atx, glue_get_byte, l);
    async_rx_init(&l->arx, glue_put_byte, l);
    v22_config_t mc = {
        .role = V22_ANSWER,
        .max_rate = cfg->max_rate,
        .tx_dbfs = cfg->tx_dbfs,
        .ans_tone_ms = cfg->ans_tone_ms,
        .get_bit = glue_get_bit,
        .put_bit = glue_put_bit,
        .status = glue_status,
        .user = l,
    };
    v22_init(&l->modem, &mc);
    v32_config_t vc = {
        .role = V32_ANSWER,
        .rates = cfg->v32_rates,
        .tx_dbfs = cfg->tx_dbfs,
        .echo_bulk = cfg->echo_bulk,
        .ac_timeout_ms = cfg->v32_ac_timeout_ms,
        .get_bit = glue_get_bit,
        .put_bit = glue_put_bit,
        .status = glue_status32,
        .user = l,
    };
    v32_init(&l->v32, &vc);
    v32_set_clean_tap(&l->v32, l->clean);
    v34_config_t v34c = {
        .role = V34_ANSWER,
        .min_rate = cfg->v34_min_rate,
        .max_rate = cfg->v34_max_rate,
        /* V.34's peaks stand about 4 dB higher above its average than V.32bis's: at the
         * level V.32bis uses they clipped in the PWM and caused bursts of bit errors */
        .tx_dbfs = cfg->tx_dbfs - LINE_V34_BACKOFF_DB,
        .echo_bulk = cfg->echo_bulk,
        .p1_silence_ms = 0,                 /* V.8 has waited its 75 ms already */
        .get_bit = glue_get_bit,
        .put_bit = glue_put_bit,
        .status = glue_status34,
        .log = glue_log34,
        .user = l,
    };
    v34_init(&l->v34, &v34c);
    v34_set_clean_tap(&l->v34, l->clean);
    v8_config_t v8c = {
        .role = V8_ANSWER,
        .modulations = (cfg->v34_enable ? V8_MOD_V34 : 0) | (cfg->v32_enable ? V8_MOD_V32 : 0) | (cfg->v22_enable ? V8_MOD_V22 : 0),
        .tx_dbfs = cfg->tx_dbfs,
        .lapm = false,
    };
    v8_init(&l->v8, &v8c);
}

void line_init(line_t *l, const line_config_t *cfg)
{
    memset(l, 0, sizeof(*l));
    l->cfg = *cfg;
    spsc_init(&l->to_dc, l->to_dc_buf, LINE_FIFO_SIZE);
    spsc_init(&l->from_dc, l->from_dc_buf, LINE_FIFO_SIZE);
    spsc_init(&l->voice, l->voice_buf, LINE_FIFO_SIZE);
    modem_setup(l);
    l->state = LINE_ONHOOK;
    if (l->cfg.line_feed) l->cfg.line_feed(l->cfg.user, true);
}

bool line_set_config(line_t *l, const line_config_t *cfg)
{
    if (l->state != LINE_ONHOOK) return false;
    l->cfg = *cfg;
    modem_setup(l);
    return true;
}

bool line_request_config(line_t *l, const line_config_t *cfg)
{
    if (l->cfg_pending) return false;
    l->pending_cfg = *cfg;
    __sync_synchronize();
    l->cfg_pending = true;
    return true;
}

void line_hangup(line_t *l) { l->host_hangup = true; }
void line_answer(line_t *l) { l->answer_req = true; }

/* host_control: one block of the host's voice samples (8-bit unsigned). They are used up at
 * 8 kHz whenever voice is on, so the host's pacing works the same whatever the Dreamcast does;
 * they reach the line only while the Dreamcast waits for a dial tone (an exchange stops the
 * tone at the first digit). */
static void voice_block(line_t *l, int16_t *tx, int n, bool play)
{
    for (int i = 0; i < n; i++) {
        int v = l->voice_on ? spsc_get(&l->voice) : -1;
        tx[i] = (play && v >= 0) ? (int16_t)((v - 128) * 256) : 0;
    }
}

void line_process(line_t *l, const int16_t *rx, int16_t *tx, int n, bool offhook)
{
    if (l->feed_off > 0) {
        l->feed_off -= n;
        if (l->feed_off <= 0 && l->cfg.line_feed) l->cfg.line_feed(l->cfg.user, true);
    }
    process_hook(l, offhook, n);
    l->t += n;
    if (l->cfg_pending && l->state == LINE_ONHOOK) {
        __sync_synchronize();
        line_set_config(l, &l->pending_cfg);
        l->cfg_pending = false;
    }
    if (l->cfg.host_control && l->answer_req) {
        l->answer_req = false;
        if (l->state == LINE_DISCONNECTED) emit(l, LEV_NO_CARRIER, 0, NULL);   /* the Dreamcast has not hung up yet */
        else if (!in_call(l->state)) {
            l->carrier_lost = 0;
            l->host_hangup = false;
            set_state(l, LINE_ANSWER_DELAY);
        }
    }
    if (l->cfg.host_control && l->host_hangup && !in_call(l->state))
        l->host_hangup = false;                  /* ATH0 outside a call: nothing to end */
    if (l->cfg.host_control && l->host_hangup && (l->state == LINE_ANSWER_DELAY || l->state == LINE_ANSWER_TONE)) {
        l->host_hangup = false;                  /* hung up before the modems started */
        end_call(l, true);
    }
    /* capture tap: the echo-cancelled input when V.32bis runs (it overwrites
     * this below), otherwise the raw input */
    for (int i = 0; i < n && i < 64; i++) l->clean[i] = rx[i];

    switch (l->state) {
    case LINE_ONHOOK:
    case LINE_DISCONNECTED:
        if (l->cfg.host_control) voice_block(l, tx, n, false);
        else memset(tx, 0, sizeof(int16_t) * n);
        break;

    case LINE_DIALTONE:
    case LINE_DIALING:
        if (l->cfg.host_control) {
            /* the host's dial tone; digits are reported, the host decides when to answer */
            voice_block(l, tx, n, l->state == LINE_DIALTONE);
            /* Without a hybrid our own dial tone comes back about as loud as the digits. Dial
             * tones are below 600 Hz and the lowest DTMF tone is 697 Hz: a 4th-order high-pass
             * at 600 Hz takes the tone down 11 dB (440 Hz) to 19 dB (350 Hz), the digits 1.3 dB. */
            for (int i = 0; i < n; i++) {
                float x = biquad_run(&l->dtmf_hp[1], biquad_run(&l->dtmf_hp[0], (float)rx[i]));
                char d = dtmf_rx_sample(&l->dtmf, x);
                if (d) add_digit(l, d);
            }
            break;
        }
        for (int i = 0; i < n; i++) {
            char d = dtmf_rx_sample(&l->dtmf, (float)rx[i]);
            if (d) add_digit(l, d);
            tx[i] = l->state == LINE_DIALTONE ? dsp_sat16(tonegen_next(&l->tone)) : 0;
        }
        l->since_digit += n;
        if (l->state == LINE_DIALTONE) {
            if (l->cfg.blind_answer_ms > 0 && l->t >= MS(l->cfg.blind_answer_ms) && l->pulse_count == 0)
                number_complete(l);
        } else if ((l->cfg.max_digits > 0 && l->ndigits >= l->cfg.max_digits) ||
                   (l->since_digit >= MS(l->cfg.digit_timeout_ms) && l->pulse_count == 0)) {
            number_complete(l);
        }
        break;

    case LINE_RINGBACK:
        for (int i = 0; i < n; i++) tx[i] = dsp_sat16(tonegen_next(&l->tone));
        if (l->t >= MS(l->cfg.ringback_ms)) set_state(l, LINE_ANSWER_DELAY);
        break;

    case LINE_ANSWER_DELAY:
        if (l->cfg.host_control) voice_block(l, tx, n, false);
        else memset(tx, 0, sizeof(int16_t) * n);
        if (l->t >= MS(l->cfg.answer_silence_ms)) {
            anstone_init(&l->ans, l->cfg.tx_dbfs, false);
            l->v8_running = l->cfg.v8_enable;
            if (l->v8_running) v8_start(&l->v8);
            set_state(l, LINE_ANSWER_TONE);
            emit(l, LEV_ANSWERING, 0, NULL);
        }
        break;

    case LINE_ANSWER_TONE: {
        /* Without V.8: plain V.25 ANS (no phase reversals), then automode.
         * With V.8: ANSam; a CM from the caller selects the modulation, and a
         * caller that never sends CM has heard a valid answer tone anyway. */
        int start = 0;                           /* 32 / 22 = start that modem, -1 = automode */
        if (l->v8_running) {
            v8_process(&l->v8, rx, tx, n);
            if (l->v8.state == V8_DONE) start = l->v8.selected == V8_MOD_V34 ? 34 : l->v8.selected == V8_MOD_V32 ? 32 : 22;
            else if (l->v8.state == V8_NO_V8 || l->v8.state == V8_FAILED) start = -1;
        } else {
            for (int i = 0; i < n; i++) tx[i] = dsp_sat16(anstone_next(&l->ans));
            if (l->t >= MS(l->cfg.ans_tone_ms)) start = -1;
        }
        if (start) {
            async_tx_init(&l->atx, glue_get_byte, l);
            async_rx_init(&l->arx, glue_put_byte, l);
            l->v32_failed = false;
            l->echo_reported = false;
            set_state(l, LINE_TRAINING);
            if (start == 34) {
                l->modulation = 34;
                v34_start(&l->v34);
            } else if (start == 32 || (start == -1 && l->cfg.v32_enable)) {
                l->modulation = 32;
                v32_start(&l->v32);
            } else {
                l->modulation = 22;
                v22_start_after_ans(&l->modem, 75);
            }
            if (l->v8_running) emit(l, LEV_STATE, (int)l->state, start == -1 ? "no V.8, automode" : "V.8 done");
            l->v8_running = false;
        }
        break;
    }

    case LINE_TRAINING:
    case LINE_DATA: {
        bool carrier;
        if (l->modulation == 34) {
            v34_process(&l->v34, rx, tx, n);
            carrier = v34_has_carrier(&l->v34) || l->v34.state != V34_DATA;
        } else if (l->modulation == 32) {
            v32_process(&l->v32, rx, tx, n);
            carrier = v32_carrier(&l->v32);
            if (!l->echo_reported && l->v32.ec_delay_measured >= 0) {
                char msg[32];
                int d = l->v32.ec_delay_measured + 8;   /* bulk = peak - 8 */
                l->echo_reported = true;
                msg[0] = 0;
                /* "echo delay N": replay --echo-delay N uses it */
                const char *p = "echo delay ";
                int k = 0;
                while (*p) msg[k++] = *p++;
                if (d >= 100) msg[k++] = (char)('0' + d / 100);
                if (d >= 10) msg[k++] = (char)('0' + (d / 10) % 10);
                msg[k++] = (char)('0' + d % 10);
                msg[k] = 0;
                emit(l, LEV_STATE, d, msg);
            }
            if (l->v32_failed) {
                l->v32_failed = false;
                if (l->state == LINE_TRAINING && l->v32_prev == V32_A_AC && l->cfg.v22_enable) {
                    /* nobody answered AC with AA: not a V.32 caller, try V.22bis */
                    /* A longer silence than V.22bis' 75 ms lets the caller's carrier
                     * detector drop after 3 s of AC before USB1 starts. SPEC-CHECK
                     * against real V.22bis callers. */
                    l->modulation = 22;
                    v22_start_after_ans(&l->modem, 400);
                    emit(l, LEV_STATE, (int)l->state, "fallback V.22bis");
                } else {
                    l->host_hangup = true;
                }
            }
        } else {
            v22_process(&l->modem, rx, tx, n);
            carrier = v22_carrier(&l->modem);
        }
        if (l->state == LINE_DATA) {
            l->carrier_lost = carrier ? 0 : l->carrier_lost + n;
            if (l->carrier_lost >= MS(l->cfg.carrier_loss_ms)) l->host_hangup = true;
        }
        if (l->host_hangup) {
            l->host_hangup = false;
            end_call(l, true);
        }
        break;
    }
    }
}
