#include "v8.h"
#include <string.h>

#define SYNC_CM_JM      0xE0
#define TAG_CALL_FUNC   0x01
#define TAG_MODULATION  0x05
#define TAG_PROTOCOLS   0x0A
#define CALL_V_SERIES   6
#define PROTOCOL_LAPM   1

#define MS(x) ((x) * 8)

const char *v8_state_name(v8_state_t s)
{
    static const char *n[] = { "IDLE", "A_ANSAM", "A_GAP", "A_JM", "C_WAIT_ANSAM", "C_CM", "C_CJ",
                               "FINAL_GAP", "DONE", "NO_V8", "FAILED" };
    return (unsigned)s < sizeof(n) / sizeof(n[0]) ? n[s] : "?";
}

const char *v8_mod_name(int m)
{
    switch (m) {
    case V8_MOD_V34: return "V.34";
    case V8_MOD_V32: return "V.32bis";
    case V8_MOD_V22: return "V.22bis";
    default: return "none";
    }
}

static void set_state(v8_t *v, v8_state_t s)
{
    v->state = s;
    v->t = 0;
    if (v->cfg.status) v->cfg.status(v->cfg.user, s, v->selected);
}

/* ---------------- message building ---------------- */

static void q_bit(v8_t *v, int b)
{
    if (v->txq_len >= (int)sizeof(v->txq) * 8) return;
    if (b) v->txq[v->txq_len >> 3] |= (uint8_t)(1 << (v->txq_len & 7));
    else v->txq[v->txq_len >> 3] &= (uint8_t)~(1 << (v->txq_len & 7));
    v->txq_len++;
}

static void q_octet(v8_t *v, uint8_t o)
{
    q_bit(v, 0);
    for (int i = 0; i < 8; i++) q_bit(v, (o >> i) & 1);
    q_bit(v, 1);
}

/* Octets of a CM or JM after the sync octet (spandsp send_cm_jm). */
static int build_cm_jm(const v8_t *v, int mods, uint8_t *out)
{
    int n = 0;
    out[n++] = (CALL_V_SERIES << 5) | TAG_CALL_FUNC;
    out[n++] = (uint8_t)(TAG_MODULATION | ((mods & V8_MOD_V34) ? 0x40 : 0));
    out[n++] = (uint8_t)(0x10 | ((mods & V8_MOD_V32) ? 0x01 : 0) | ((mods & V8_MOD_V22) ? 0x02 : 0));
    if (v->cfg.lapm) out[n++] = (PROTOCOL_LAPM << 5) | TAG_PROTOCOLS;
    return n;
}

static void queue_cm_jm(v8_t *v, int mods)
{
    uint8_t body[8];
    int n = build_cm_jm(v, mods, body);
    v->txq_len = v->txq_bit = 0;
    for (int i = 0; i < 10; i++) q_bit(v, 1);     /* preamble: ten ones */
    q_octet(v, SYNC_CM_JM);
    for (int i = 0; i < n; i++) q_octet(v, body[i]);
}

static void queue_cj(v8_t *v)
{
    v->txq_len = v->txq_bit = 0;
    for (int i = 0; i < 3; i++) q_octet(v, 0x00);
}

/* FSK bit source: repeats the queued message (CM / JM), sends CJ once. */
static int tx_bit(void *u)
{
    v8_t *v = u;
    if (v->txq_len == 0) return 1;
    if (v->txq_bit >= v->txq_len) {
        if (v->state == V8_C_CJ && v->cj_queued) return -1;   /* CJ sent: stop the carrier */
        if (v->state == V8_C_CJ) { queue_cj(v); v->cj_queued = true; }   /* CM finished: now CJ */
        else v->txq_bit = 0;                     /* repeat CM / JM */
    }
    int b = (v->txq[v->txq_bit >> 3] >> (v->txq_bit & 7)) & 1;
    v->txq_bit++;
    return b;
}

/* ---------------- message parsing ---------------- */

static int parse_mods(const uint8_t *m, int n)
{
    int mods = 0;
    for (int i = 0; i < n; i++) {
        if ((m[i] & 0x1F) == TAG_MODULATION) {
            if (m[i] & 0x40) mods |= V8_MOD_V34;
            if (i + 1 < n && (m[i + 1] & 0x38) == 0x10) {
                if (m[i + 1] & 0x01) mods |= V8_MOD_V32;
                if (m[i + 1] & 0x02) mods |= V8_MOD_V22;
            }
            break;
        }
    }
    return mods;
}

static void message_done(v8_t *v)
{
    if (v->msg_len >= 2 && (v->msg[0] & 0x1F) == TAG_CALL_FUNC) {
        if (v->msg_len == v->last_len && memcmp(v->msg, v->last_msg, (size_t)v->msg_len) == 0) v->same_count++;
        else v->same_count = 1;
        memcpy(v->last_msg, v->msg, (size_t)v->msg_len);
        v->last_len = v->msg_len;
    }
    v->msg_len = 0;
}

static void rx_bit(void *u, int bit)
{
    v8_t *v = u;
    v->bs = (v->bs >> 1) | ((uint32_t)bit << 19);
    if (v->bs == 0xF03FF) {                      /* ten ones + framed 0xE0: a CM or JM starts */
        if (v->synced) message_done(v);
        v->synced = true;
        v->bit_cnt = 0;
        v->msg_len = 0;
        v->zero_count = 0;
        return;
    }
    if (!v->synced) return;
    v->bit_cnt++;
    if ((v->bs & 0x80400) == 0x80000 && v->bit_cnt >= 10) {   /* start 0 ... stop 1 */
        uint8_t o = (uint8_t)((v->bs >> 11) & 0xFF);
        v->bit_cnt = 0;
        if (o == 0) { if (++v->zero_count >= 3) v->got_cj = true; }
        else v->zero_count = 0;
        if (o != 0 && v->msg_len < (int)sizeof(v->msg)) v->msg[v->msg_len++] = o;
        /* a message followed by ten ones ends without a new sync: finish it when
         * the octet stream stops (handled by the next sync or by CJ) */
    }
}

/* ---------------- main ---------------- */

void v8_init(v8_t *v, const v8_config_t *cfg)
{
    dsp_init();
    memset(v, 0, sizeof(*v));
    v->cfg = *cfg;
    if (v->cfg.ansam_ms <= 0) v->cfg.ansam_ms = 5000;
    v->state = V8_IDLE;
}

void v8_start(v8_t *v)
{
    v8_config_t c = v->cfg;
    memset(v, 0, sizeof(*v));
    v->cfg = c;
    /* we receive on the other side's channel */
    fsk_rx_init(&v->fsk_rx, c.role == V8_ANSWER ? FSK_V21_CH1 : FSK_V21_CH2, rx_bit, v);
    tonedet_init(&v->ansdet, 2100.0f, 160);
    v->ansam_amp = dsp_db_to_amp(c.tx_dbfs);
    set_state(v, c.role == V8_ANSWER ? V8_A_ANSAM : V8_C_WAIT_ANSAM);
}

static int choose(int mods)
{
    if (mods & V8_MOD_V34) return V8_MOD_V34;
    if (mods & V8_MOD_V32) return V8_MOD_V32;
    if (mods & V8_MOD_V22) return V8_MOD_V22;
    return 0;
}

void v8_process(v8_t *v, const int16_t *rx, int16_t *tx, int n)
{
    for (int i = 0; i < n; i++) {
        float x = (float)rx[i], y = 0;
        if (v->state == V8_IDLE || v->state == V8_DONE || v->state == V8_NO_V8 || v->state == V8_FAILED) {
            tx[i] = 0;
            continue;
        }
        fsk_rx_sample(&v->fsk_rx, x);
        v->t++;

        switch (v->state) {
        case V8_A_ANSAM:
            /* ANSam: 2100 Hz, amplitude modulated 20 % by 15 Hz (V.8, spandsp) */
            y = v->ansam_amp * (1.0f + 0.2f * dsp_sin(v->am_ph)) * dsp_sin(v->car_ph) / 1.2f;
            v->am_ph += dsp_hz_to_phase_inc(15.0f);
            v->car_ph += dsp_hz_to_phase_inc(2100.0f);
            if (v->same_count >= 2) {
                v->far_modulations = parse_mods(v->last_msg, v->last_len);
                v->selected = choose(v->far_modulations & v->cfg.modulations);
                if (!v->selected) { set_state(v, V8_FAILED); break; }
                set_state(v, V8_A_GAP);
            } else if (v->t >= MS(v->cfg.ansam_ms)) {
                set_state(v, V8_NO_V8);
            }
            break;
        case V8_A_GAP:
            if (v->t >= MS(75)) {
                queue_cm_jm(v, v->far_modulations & v->cfg.modulations);
                fsk_tx_init(&v->fsk_tx, FSK_V21_CH2, v->cfg.tx_dbfs, tx_bit, v);
                v->got_cj = false;
                set_state(v, V8_A_JM);
            }
            break;
        case V8_A_JM:
            y = fsk_tx_sample(&v->fsk_tx);
            if (v->got_cj) set_state(v, V8_FINAL_GAP);
            else if (v->t >= MS(5000)) set_state(v, V8_FAILED);
            break;

        case V8_C_WAIT_ANSAM:
            /* SPEC-CHECK: V.8 caller waits for ANSam (and checks its 15 Hz AM) then
             * at least 0.5 s before CM; this simulator caller uses 2100 Hz + 500 ms */
            tonedet_sample(&v->ansdet, x, 0.5f, 200.0f);
            if (v->ansdet.hits >= 25) {          /* 500 ms of 2100 Hz */
                queue_cm_jm(v, v->cfg.modulations);
                fsk_tx_init(&v->fsk_tx, FSK_V21_CH1, v->cfg.tx_dbfs, tx_bit, v);
                v->same_count = 0;
                set_state(v, V8_C_CM);
            } else if (v->t >= MS(60000)) {         /* a calling modem waits S7 (up to 60 s) for an answer */
                set_state(v, V8_NO_V8);
            }
            break;
        case V8_C_CM:
            y = fsk_tx_sample(&v->fsk_tx);
            if (v->same_count >= 2) {
                v->far_modulations = parse_mods(v->last_msg, v->last_len);
                v->selected = choose(v->far_modulations & v->cfg.modulations);
                /* CJ follows once the CM being sent is complete (tx_bit switches) */
                v->cj_queued = false;
                set_state(v, V8_C_CJ);
            } else if (v->t >= MS(5000)) {
                set_state(v, V8_FAILED);
            }
            break;
        case V8_C_CJ:
            y = fsk_tx_sample(&v->fsk_tx);
            if (!v->fsk_tx.on) set_state(v, V8_FINAL_GAP);
            break;

        case V8_FINAL_GAP:
            if (v->t >= MS(75)) set_state(v, v->selected ? V8_DONE : V8_FAILED);
            break;
        default:
            break;
        }
        tx[i] = dsp_sat16(y);
    }
}
