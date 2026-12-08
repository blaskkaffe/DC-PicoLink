/*
 * dcmodem - line controller: the "telephone exchange + answering modem" that
 * the Dreamcast's modem talks to.
 *
 *   on-hook -> (Dreamcast lifts) -> dial tone -> DTMF or pulse digits
 *   -> end of number (timeout) -> ringback -> answer tone (V.25 ANS)
 *   -> automode: V.32bis (AC/AA ...), falling back to V.22bis if no V.32 caller answers
 *   -> data mode, bytes in/out through lock-free FIFOs
 *   -> carrier loss / hang-up -> back to on-hook
 *
 * Hardware-independent. Call dcm_line_process() from the audio loop with one
 * block of samples (any size; 40 samples = 5 ms is a good choice) and the
 * current hook state from the loop-current detector. The data FIFOs may be
 * used from another core or task (single producer / single consumer each).
 */
#ifndef DCM_LINECTL_H
#define DCM_LINECTL_H

#include "v22bis.h"
#include "v32bis.h"
#include "v34.h"
#include "v8.h"
#include "async.h"
#include "tones.h"
#include "spsc.h"

typedef enum {
    LINE_ONHOOK = 0,
    LINE_DIALTONE,          /* off-hook, playing dial tone, waiting for the first digit */
    LINE_DIALING,           /* collecting digits */
    LINE_RINGBACK,          /* number complete, playing ringback before answering */
    LINE_ANSWER_DELAY,      /* short silence before the answer tone */
    LINE_ANSWER_TONE,       /* 2100 Hz V.25 answer tone */
    LINE_TRAINING,          /* modem handshake in progress */
    LINE_DATA,              /* connected */
    LINE_DISCONNECTED       /* call over (no carrier / host hang-up), waiting for on-hook */
} line_state_t;

typedef enum {
    LEV_OFFHOOK = 0,        /* Dreamcast lifted the line */
    LEV_ONHOOK,             /* Dreamcast hung up */
    LEV_DIGIT,              /* arg = digit character */
    LEV_DIALED,             /* str = dialled number (may be empty for blind answer) */
    LEV_ANSWERING,
    LEV_CONNECT,            /* arg = bit rate, str = modulation ("V.32bis" / "V.22bis") */
    LEV_NO_CARRIER,         /* handshake failed or carrier lost */
    LEV_STATE               /* arg = new line_state_t (for logging) */
} line_event_t;

typedef void (*line_event_fn)(void *user, line_event_t ev, int arg, const char *str);
typedef void (*line_feed_fn)(void *user, bool on);

typedef struct {
    dialtone_region_t region;   /* dial tone / ringback cadence */
    float tone_dbfs;            /* call-progress tone level, per tone (default -13) */
    float tx_dbfs;              /* modem transmit level (default -12) */
    int max_rate;               /* V.22bis: 2400 or 1200 */
    bool v32_enable;            /* try V.32bis first (default true) */
    int v32_rates;              /* V32_RATE_* mask offered (default all) */
    bool v22_enable;            /* V.22bis/V.22 as the last resort (default true) */
    bool v34_enable;            /* offer V.34 in V.8 (needs v8_enable) */
    int v34_min_rate, v34_max_rate;   /* bit/s, 2400..33600 */
    int echo_bulk;              /* audio-path delay seen by the echo canceller, samples; -1 = measure (default) */
    int v32_ac_timeout_ms;      /* how long to wait for a V.32 caller before falling back to V.22bis (default 3000) */
    bool v8_enable;             /* answer with ANSam and negotiate by V.8 (default false until verified on hardware);
                                   callers that do not send CM fall back to automode */
    int digit_timeout_ms;       /* silence after last digit that ends the number (default 2000) */
    int max_digits;             /* answer immediately after this many digits (0 = no limit) */
    int blind_answer_ms;        /* answer if no digit arrives after off-hook (0 = never, default 6000) */
    int ringback_ms;            /* ringback played before answering (default 1000, 0 = none) */
    int answer_silence_ms;      /* silence between ringback and answer tone (default 300) */
    int ans_tone_ms;            /* V.25 answer tone length (spec 2600..4000, default 3300) */
    int carrier_loss_ms;        /* carrier loss in data mode that ends the call (default 1500) */
    int disconnect_break_ms;    /* loop-current break used to signal disconnect (default 600, 0 = none) */
    bool host_control;          /* USB-modem mode: a host drives the line with AT commands (lib/atmodem.h).
                                   No dial tone or answer of our own: the host plays its dial tone as voice
                                   samples (line_voice_write), digits are only reported, and the line
                                   answers when the host says so (line_answer). A call that ends for any
                                   reason reports LEV_NO_CARRIER. */
    line_event_fn event;
    line_feed_fn line_feed;     /* optional: switch loop current on/off */
    void *user;
} line_config_t;

#define LINE_FIFO_SIZE 2048
#define LINE_V34_BACKOFF_DB 4.0f      /* V.34 is sent this much below tx_dbfs (headroom for its peaks) */
#define LINE_MAX_NUMBER 32

typedef struct {
    line_config_t cfg;
    line_state_t state;
    int t;                      /* samples in current state */
    int since_digit;            /* samples since last digit */
    char number[LINE_MAX_NUMBER + 1];
    int ndigits;

    /* hook debouncing and pulse dialling */
    bool hook_raw_last;
    int hook_stable;            /* samples the raw hook input has been stable */
    bool offhook;               /* debounced */
    int pulse_count;
    bool in_break;
    int break_len, make_len;

    tonegen_t tone;
    dtmf_rx_t dtmf;
    v22_t modem;                /* V.22bis */
    v32_t v32;                  /* V.32bis */
    v34_t v34;                  /* V.34 */
    int modulation;             /* 0 = none, 22 = V.22bis, 32 = V.32bis, 34 = V.34 */
    v32_state_t v32_prev;       /* last V.32 state before a failure */
    bool v32_failed;
    anstone_t ans;
    v8_t v8;
    bool v8_running;
    int16_t clean[64];          /* echo-cancelled input of the last block (capture tap) */
    bool echo_reported;
    async_tx_t atx;
    async_rx_t arx;
    int carrier_lost;
    int feed_off;               /* samples left with loop current off */
    volatile bool host_hangup;

    spsc_t to_dc, from_dc;      /* to_dc: host -> Dreamcast, from_dc: Dreamcast -> host */
    uint8_t to_dc_buf[LINE_FIFO_SIZE], from_dc_buf[LINE_FIFO_SIZE];

    /* host_control */
    spsc_t voice;               /* host -> line: 8-bit unsigned samples at 8 kHz */
    uint8_t voice_buf[LINE_FIFO_SIZE];
    volatile bool voice_on;     /* the host is in voice transmit (AT+VTX) */
    volatile bool answer_req;   /* the host sent ATA */
    biquad_t dtmf_hp[2];        /* takes our own dial tone out before the DTMF detector (no hybrid) */
    line_config_t pending_cfg;  /* line_request_config(): applied at the next on-hook moment */
    volatile bool cfg_pending;
    uint32_t overruns;
} line_t;

void line_config_defaults(line_config_t *cfg);
void line_init(line_t *l, const line_config_t *cfg);
/* offhook: raw loop-current detector output for this block (true = current flowing). */
void line_process(line_t *l, const int16_t *rx, int16_t *tx, int n, bool offhook);
void line_hangup(line_t *l);                       /* host request: end the call */
/* host_control only (safe from another core: they set flags / feed a FIFO) */
void line_answer(line_t *l);                       /* answer now (ATA) */
static inline void line_voice(line_t *l, bool on) { l->voice_on = on; }
static inline size_t line_voice_write(line_t *l, const uint8_t *p, size_t n) { return spsc_write(&l->voice, p, n); }
static inline uint32_t line_voice_space(line_t *l) { return spsc_free(&l->voice); }
/* Change settings between calls. Ignored (returns false) unless on-hook. FIFOs are untouched,
 * so this is safe while another core is using line_read()/line_write(). */
bool line_set_config(line_t *l, const line_config_t *cfg);
/* From another core: the new settings are taken over by line_process() as soon as the line is
 * on-hook. Returns false if an earlier request is still waiting (try again later). */
bool line_request_config(line_t *l, const line_config_t *cfg);
const char *line_state_name(line_state_t s);
int line_rate(const line_t *l);                    /* connected bit rate, 0 if none */

/* Data path (safe from another core: one producer, one consumer each) */
static inline size_t line_write(line_t *l, const uint8_t *p, size_t n) { return spsc_write(&l->to_dc, p, n); }
static inline size_t line_read(line_t *l, uint8_t *p, size_t n) { return spsc_read(&l->from_dc, p, n); }
static inline uint32_t line_write_space(line_t *l) { return spsc_free(&l->to_dc); }

#endif
