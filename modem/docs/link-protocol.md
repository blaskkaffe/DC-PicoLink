# RP2350 ↔ ESP32-S3 link protocol (version 1)

UART at 921600 baud, 8N1, no flow control. Framing is HDLC-like:

```
0x7E | type | payload (0..256 bytes) | crc16 lo | crc16 hi | 0x7E
```

Inside a frame, 0x7E and 0x7D are sent as 0x7D followed by the byte XOR 0x20.
The CRC is CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection) over
the type and payload; `crc("123456789") = 0x29B1`. Frames with a bad CRC are
dropped. All integers are little-endian.

The implementation is `lib/link.c` (C, both chips) and `tools/capture.py`
(Python).

## Messages

| Type | Name | Direction | Payload |
| --- | --- | --- | --- |
| 0x01 | DATA | both | Raw bytes to or from the Dreamcast |
| 0x02 | PING | both | Anything; answered with PONG carrying the same bytes |
| 0x03 | PONG | both | |
| 0x10 | EVENT | RP → ESP | u8 event, i32 arg, optional text (see below) |
| 0x11 | LOG | RP → ESP | Text |
| 0x12 | STATUS | RP → ESP | u8 line state, u16 rate, u32 overruns, u32 FIFO free. Sent every second and on request |
| 0x13 | HELLO | RP → ESP | u8 protocol version, firmware id text. Sent at boot |
| 0x14 | CREDIT | RP → ESP | u32 total bytes the modem has taken from its to-Dreamcast FIFO (free-running) |
| 0x15 | TAP | RP → ESP | One 5 ms block: 40 × i16 line input, 40 × i16 line output, 40 × i16 echo-cancelled input |
| 0x20 | HANGUP | ESP → RP | End the current call |
| 0x21 | SET | ESP → RP | u8 key, i32 value |
| 0x22 | GET_STATUS | ESP → RP | Empty |

### Events (`line_event_t`)

| Value | Event | arg / text |
| --- | --- | --- |
| 0 | OFFHOOK | |
| 1 | ONHOOK | |
| 2 | DIGIT | digit character |
| 3 | DIALED | number of digits; text = number |
| 4 | ANSWERING | |
| 5 | CONNECT | bit rate; text = modulation ("V.32bis" or "V.22bis") |
| 6 | NO_CARRIER | |
| 7 | STATE | new line state; text = state name. Also used for the boot codec check and notes such as "fallback V.22bis" |

Line states: 0 ONHOOK, 1 DIALTONE, 2 DIALING, 3 RINGBACK, 4 ANSWER_DELAY,
5 ANSWER_TONE, 6 TRAINING, 7 DATA, 8 DISCONNECTED.

### SET keys

| Key | Meaning | Applied |
| --- | --- | --- |
| 1 | Maximum rate: 1200/2400 = V.22bis only; 4800–14400 = V.32bis up to that rate, V.22bis fallback | Next call |
| 2 | Transmit level, 0.1 dBFS units (e.g. -120) | Next call |
| 3 | Digit timeout, ms | Next call |
| 4 | Blind answer delay, ms (0 = off) | Next call |
| 5 | Dial tone region: 0 US, 1 EU/Sweden, 2 JP, 3 UK | Next call |
| 6 | Answer tone length, ms | Next call |
| 7 | Audio tap on (1) / off (0) | Immediately |
| 8 | V.8 negotiation on (1) / off (0) | Next call |

## Flow control

The modem's to-Dreamcast FIFO holds 2048 bytes, but the network side must not
fill it. At 2400 bit/s that would be 8.5 seconds of queued data, and every
game packet would wait behind it. The ESP keeps `bytes sent − CREDIT` below
`CONFIG_DCM_INFLIGHT_CAP` (default 256 bytes, about 1 s at 2400 bit/s) and
drops PPP output when its own small buffer is full. TCP backs off by itself,
and UDP game traffic stays fresh instead of arriving late.

Dreamcast-to-network data needs no flow control: the ESP easily keeps up with
240 bytes/s.

## In the single-chip build (Option A)

The same boundary stays, without the wire format: DATA becomes
`line_read()` / `line_write()` on the modem's lock-free FIFOs, EVENT becomes a
callback queue, and CREDIT becomes reading the FIFO fill level directly.
