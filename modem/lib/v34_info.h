/*
 * dcmodem - V.34 Phase 2 signalling (Milestone 3, first slice).
 *
 * INFO0 / INFO1c / INFO1a frames: building, parsing, CRC; and the 600 bit/s
 * DPSK modem that carries them (caller transmits on 1200 Hz, answerer on
 * 2400 Hz; a 1 bit flips the phase by 180 degrees).
 *
 * Frame layout, bit order and CRC follow spandsp's v34tx.c (verified
 * reference): fill 1111 + sync 01110010 (first bit in time first), fields
 * LSB first, CRC-16 (x^16+x^12+x^5+1, reflected 0x8408, init 0xFFFF) over
 * bits 12..end of fields, sent LSB first, then fill 1111.
 */
#ifndef DCM_V34_INFO_H
#define DCM_V34_INFO_H

#include "dsp.h"

/* symbol rate index: 0 = 2400, 1 = 2743, 2 = 2800, 3 = 3000, 4 = 3200, 5 = 3429 */
typedef struct {
    bool r2743, r2800, r3429, r3000_low, r3000_high, r3200_low, r3200_high;
    bool allow_3429;
    bool power_reduction;
    int max_rate_diff;        /* 0..5 */
    bool cme;
    bool c1664;               /* up to 1664-point constellations */
    int clock_source;         /* 0 internal */
    bool ack;                 /* acknowledges a correctly received INFO0 */
} v34_info0_t;

typedef struct {
    bool high_carrier;
    int preemph;              /* 0..10 */
    int max_rate;             /* 0..14, multiples of 2400 bit/s; 0 = symbol rate unusable */
} v34_rate_info_t;

typedef struct {              /* sent by the caller after line probing */
    int power_red, add_power_red, md;
    v34_rate_info_t rate[6];
    int freq_offset;          /* -512..511, 0.02 Hz units; -512 = unknown */
} v34_info1c_t;

typedef struct {              /* sent by the answerer after line probing */
    int power_red, add_power_red, md;
    bool high_carrier;
    int preemph, max_rate;
    int rate_a_to_c, rate_c_to_a;   /* symbol rate indices */
    int freq_offset;
} v34_info1a_t;

typedef enum { V34_INFO0 = 0, V34_INFO1C, V34_INFO1A } v34_info_kind_t;

#define V34_INFO_MAX_BITS 112
/* Build a frame as a bit array (one bit per byte, first in time first). Returns the bit count. */
int v34_info0_build(const v34_info0_t *in, uint8_t *bits);
int v34_info1c_build(const v34_info1c_t *in, uint8_t *bits);
int v34_info1a_build(const v34_info1a_t *in, uint8_t *bits);
int v34_info_length(v34_info_kind_t k);           /* 49, 109, 70 */
uint16_t v34_info_crc(const uint8_t *bits, int first, int last);   /* inclusive */

/* Incremental frame receiver: feed bits, get a parsed frame when one with a good CRC completes. */
typedef struct {
    v34_info_kind_t expect;
    uint8_t win[V34_INFO_MAX_BITS];   /* last bits received (circular) */
    int wpos, filled;
    uint8_t bits[V34_INFO_MAX_BITS];  /* the frame found */
    uint32_t crc_errors;              /* sync matched but CRC failed */
} v34_info_rx_t;

void v34_info_rx_init(v34_info_rx_t *r, v34_info_kind_t expect);
/* Returns true when a complete, CRC-correct frame of the expected kind is in r->bits. */
bool v34_info_rx_bit(v34_info_rx_t *r, int bit);
void v34_info0_parse(const uint8_t *bits, v34_info0_t *out);
void v34_info1c_parse(const uint8_t *bits, v34_info1c_t *out);
void v34_info1a_parse(const uint8_t *bits, v34_info1a_t *out);

/* ---- 600 bit/s DPSK (V.34 10.1.2.1) ---- */
typedef int  (*dpsk_get_bit_fn)(void *user);      /* -1 = idle (send ones = alternating phase? no: send 1s) */
typedef void (*dpsk_put_bit_fn)(void *user, int bit);

#define DPSK_SPAN 8
#define DPSK_MF_TAPS 107

typedef struct {
    uint32_t ph, inc;
    float gain;
    float sym[DPSK_SPAN];     /* BPSK: real symbols only */
    int head, u;
    float level;              /* current +1 / -1 */
    bool on;
    dpsk_get_bit_fn get_bit;
    void *user;
} dpsk_tx_t;

typedef struct {
    uint32_t ph, inc;
    cf_t hist[DPSK_MF_TAPS];
    int pos;
    float pow, agc;
    cf_t yq[4];
    float tnext;
    int half;
    cf_t prev, mid;
    bool carrier;
    int on_count, off_count;
    float noise;
    int tacq_n;
    cf_t tacq;
    uint32_t tph, tinc;       /* baud-rate phase for the continuous timing estimate */
    cf_t tlk;
    int slip_n;
    dpsk_put_bit_fn put_bit;
    void *user;
} dpsk_rx_t;

void dpsk_tx_init(dpsk_tx_t *t, float carrier_hz, float dbfs, dpsk_get_bit_fn fn, void *user);
float dpsk_tx_sample(dpsk_tx_t *t);
void dpsk_rx_init(dpsk_rx_t *r, float carrier_hz, dpsk_put_bit_fn fn, void *user);
void dpsk_rx_sample(dpsk_rx_t *r, float x);

#endif
