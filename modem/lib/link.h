/*
 * dcmodem - framed link between the modem MCU (RP2350) and the network MCU
 * (ESP32-S3), used in the two-chip build (Option B).
 *
 * Wire format (HDLC-like, byte stuffed):
 *     0x7E | type | payload ... | crc16_lo | crc16_hi | 0x7E
 * 0x7E and 0x7D inside the frame are sent as 0x7D, (byte ^ 0x20).
 * CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) over type + payload.
 * Max payload 256 bytes. Frames with a bad CRC are dropped silently.
 *
 * In the single-chip build (Option A) the same message types are passed as
 * function calls / queues instead, so link_msg_t is the boundary to keep.
 *
 * See docs/link-protocol.md for the message list.
 */
#ifndef DCM_LINK_H
#define DCM_LINK_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define LINK_FLAG 0x7E
#define LINK_ESC  0x7D
#define LINK_MAX_PAYLOAD 256
#define LINK_MAX_WIRE (2 + 2 * (1 + LINK_MAX_PAYLOAD + 2))

typedef enum {
    /* both directions */
    LINK_DATA      = 0x01,  /* bytes to (ESP->RP) or from (RP->ESP) the Dreamcast */
    LINK_PING      = 0x02,  /* payload echoed back in a PONG */
    LINK_PONG      = 0x03,
    /* modem MCU -> network MCU */
    LINK_EVENT     = 0x10,  /* u8 event (line_event_t), i32 arg (LE), then optional text */
    LINK_LOG       = 0x11,  /* text */
    LINK_STATUS    = 0x12,  /* u8 line state, u16 rate, u32 overruns, u32 fifo free (LE) */
    LINK_HELLO     = 0x13,  /* u8 protocol version, text firmware id; sent at boot */
    LINK_CREDIT    = 0x14,  /* u32 total bytes the modem has taken from its to-Dreamcast FIFO (LE,
                               free-running). Sent when it changes, at most every 20 ms. The
                               network side keeps (bytes sent - credit) below its in-flight cap. */
    LINK_TAP       = 0x15,  /* audio capture, one 5 ms block: 40 x i16 LE line input, 40 x i16 LE line
                               output, 40 x i16 LE echo-cancelled input. Only while LINK_KEY_TAP = 1. */
    /* network MCU -> modem MCU */
    LINK_HANGUP    = 0x20,  /* end the current call */
    LINK_SET       = 0x21,  /* u8 key, i32 value (LE): runtime configuration */
    LINK_GET_STATUS= 0x22,
} link_type_t;

#define LINK_PROTOCOL_VERSION 1

/* LINK_SET keys */
typedef enum {
    LINK_KEY_MAX_RATE = 1,         /* 1200 / 2400 */
    LINK_KEY_TX_LEVEL_DB10 = 2,    /* transmit level in 0.1 dBFS, e.g. -120 */
    LINK_KEY_DIGIT_TIMEOUT_MS = 3,
    LINK_KEY_BLIND_ANSWER_MS = 4,
    LINK_KEY_REGION = 5,           /* dialtone_region_t */
    LINK_KEY_ANS_TONE_MS = 6,
    LINK_KEY_TAP = 7,              /* 1 = stream line audio as LINK_TAP frames */
    LINK_KEY_V8_ENABLE = 8,        /* 1 = answer with ANSam and negotiate by V.8 */
} link_key_t;

uint16_t link_crc16(const uint8_t *p, size_t n, uint16_t crc);

/* Encodes a frame into out (at least LINK_MAX_WIRE bytes). Returns length. */
size_t link_encode(uint8_t type, const uint8_t *payload, size_t len, uint8_t *out);

/* Incremental decoder */
typedef struct {
    uint8_t buf[1 + LINK_MAX_PAYLOAD + 2];
    size_t n;
    bool esc, in_frame;
    uint32_t crc_errors, overflows;
} link_dec_t;

typedef void (*link_frame_fn)(void *user, uint8_t type, const uint8_t *payload, size_t len);

void link_dec_init(link_dec_t *d);
void link_dec_feed(link_dec_t *d, const uint8_t *p, size_t n, link_frame_fn fn, void *user);

/* Little-endian helpers */
static inline void link_put_i32(uint8_t *p, int32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline int32_t link_get_i32(const uint8_t *p)
{
    return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

#endif
