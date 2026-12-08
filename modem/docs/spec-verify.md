# Items to check against the specifications

The simulator can't catch a protocol mistake, because both simulated modems
share the same code. A mistake would show up only against the real Dreamcast
modem. Items marked **verified** were checked against spandsp, an independent
implementation (LGPL; used as a reference only). The rest come from memory of
the ITU-T texts and are for the first captures to settle.

## V.22 / V.22bis (`lib/v22bis.c`)

All rows below were **verified** against spandsp's V.22bis except the guard
tone (not used) and the S1 detection threshold (a receiver choice).

| Item | Implemented as | Where to check |
| --- | --- | --- |
| Carriers | answer 2400 Hz, call 1200 Hz, 600 baud | V.22 §2 |
| Pulse shaping | Square-root raised cosine, 75 % roll-off | V.22 §2.3 |
| Differential phase (Q1Q2) | 00 → +90°, 01 → 0°, 10 → +180°, 11 → +270° | V.22 Table 1 / V.22bis Table 1 |
| 16-point mapping (Q3Q4) in quadrant 1 | 00 (1,1), 01 (3,1), 10 (1,3), 11 (3,3); other quadrants rotated | V.22bis Figure 2 |
| 1200 bit/s points | the Q3Q4 = 01 point of each quadrant | V.22bis §2.4 |
| Scrambler | 1 + x⁻¹⁴ + x⁻¹⁷, invert after 64 consecutive ones | V.22 §5 |
| Answer tone | 2100 Hz, 3.3 s, no phase reversals, then 75 ms silence | V.22bis §6.3, V.25 |
| USB1 | answerer sends unscrambled ones at 1200 after the silence | V.22bis §6.3.1.2 |
| Caller after USB1 | 155 ms detect, 456 ms silence, then S1 100 ms, then SB1 | V.22bis §6.3.1.1 |
| S1 | unscrambled 00/11 dibits alternating, 100 ms | V.22bis §6.3 |
| 2400 switch | SB1 at 1200 for 500 ms after S1, then SB1 at 2400 for 200 ms, then data | V.22bis §6.3 |
| V.22 fallback | SB1 765 ms (answer); caller waits 270 + 765 ms | V.22 §6.3 |
| Guard tone | Not sent (the 1800 Hz guard tone is optional and has no use on our own line) | V.22 §2.2 |
| Async framing | 8N1 start-stop over the bit pump; stop-bit deletion as in V.14 | V.14 |

If the Dreamcast never gets past the handshake, check the S1/USB1 timing rows
first. If it connects but the data is garbage, check the mapping and the
scrambler. A capture shows which in one look.

## V.32bis (`lib/v32bis.c`)

| Item | Implemented as | Status |
| --- | --- | --- |
| Carrier, symbol rate | 1800 Hz, 2400 baud | verified |
| Constellations 4800–14400, ABCD points | Generated from the standard's coordinates (`lib/v32bis_tables.h`) | verified |
| 8-state trellis encoder, differential encoding | As V.17 / V.32bis | verified |
| 4800 bit/s differential code | q 0→+90°, 1→+180°, 2→0°, 3→+270° | verified |
| Scramblers | answer 1+x⁻⁵+x⁻²³, call 1+x⁻¹⁸+x⁻²³ | verified |
| R/E word sync | R: (w & 0x888F) = 0x8880; E: = 0x888F; rate bits 0x1660 | verified |
| Transmit / receive filters | RRC 25 % / 50 % roll-off | verified (as spandsp) |
| AC, CA, AA, CC, S, SN | AC = ACAC..., CA its reversal, AA/CC steady A/C, S = ABAB, SN = CDCD | SPEC-CHECK |
| Answer start-up | AC ≥ 64T until AA; CA until the AA→CC reversal; AC 64T; 16T silence; S 256T; SN 16T; TRN | SPEC-CHECK |
| Call start-up | AA after AC; CC 64T after the AC→CA reversal; silence after CA→AC | SPEC-CHECK |
| TRN dibit mapping | 00→C, 01→D, 10→B, 11→A (first bit MSB), as V.17 | SPEC-CHECK |
| First TRN length | 2048T (minimum is 1280T; check the allowed maximum) | SPEC-CHECK |
| R1 | (rates & 0x1660) \| 0x8990, sent until the caller's S | SPEC-CHECK |
| Answerer silent while the caller trains | yes | SPEC-CHECK |
| R3 / E content | R3 = 0x8880 \| one rate bit; E = 0x888F \| the same bit | SPEC-CHECK |
| E placement | after a complete R word | SPEC-CHECK |
| B1 | 128T scrambled ones at the data rate | SPEC-CHECK |
| Fallback gap V.32 → V.22bis | 400 ms of silence after AC | SPEC-CHECK |

If a capture shows the Dreamcast stopping in the handshake, the state it
stops in points at the row to check.

## V.8 (`lib/v8.c`, `lib/fsk.c`)

| Item | Implemented as | Status |
| --- | --- | --- |
| V.21 channels | caller 980/1180 Hz, answerer 1650/1850 Hz, 300 bit/s | standard |
| Framing | 10 ones, sync 0xE0, octets with start/stop bits, LSB first | verified |
| CM/JM octets | call function (6<<5)\|1; modulation 0x05 \| V.34 0x40; 0x10 \| V.32 0x01 \| V.22 0x02 | verified |
| CJ | three zero octets | verified |
| ANSam | 2100 Hz, 20 % AM at 15 Hz, up to 5 s waiting for CM | verified |
| Accept CM/JM | two identical messages in a row | verified |
| After CJ | 75 ms silence, then the selected modulation | verified |
| V.32bis start-up after V.8 | same as after ANS (answerer begins with AC) | SPEC-CHECK |

## V.34 Phase 2 (`lib/v34_info.c`)

| Item | Implemented as | Status |
| --- | --- | --- |
| INFO fill + sync | 1111 then 01110010, first in time first (0x4EF sent LSB first) | verified |
| INFO0 / INFO1c / INFO1a field order and widths | as spandsp v34tx.c (49 / 109 / 70 bits) | verified |
| CRC | x¹⁶+x¹²+x⁵+1, reflected (0x8408), init 0xFFFF, over bit 12 to end of fields, sent LSB first | verified bit-exact (`make oracle`) |
| DPSK | 600 baud, caller 1200 Hz / answerer 2400 Hz, 1 = 180° phase change | verified |
| Framing in the receiver | sliding window (sync can occur inside a payload) | receiver choice |

## V.34 start-up and data mode (`lib/v34.c`, `lib/v34_data.c`)

The data path (framing, shell mapping, trellis, precoder, scramblers) is checked against
spandsp's tables by `build/test_v34_data` (130 of 130 cases). The start-up signals were read
from the V.34 text without its figures, so they wait for a real modem.

| Item | Implemented as | Status |
| --- | --- | --- |
| Shell mapping, ring sizes, superconstellation (4Z+1, ties: larger imaginary part first) | as spandsp | verified |
| Scramblers | GPC (tap 17) for the caller's transmitter, GPA (tap 4) for the answerer's | verified |
| V0 pattern for J = 7 / J = 8 | 01110111111110 / 0111011111111010, from a 4D index that is a multiple of 2P | verified |
| Y0 timing in the trellis | Y0 of 4D symbol m from the encoder state at m; spandsp's reading one symbol later is the build switch `-DV34_Y0_SPANDSP` | SPEC-CHECK |
| Table 13 entry [4][4] | 0, as spandsp (the text we had could also be read as 0001) | SPEC-CHECK |
| Tone A / B, reversals | 2400 Hz (+ 1800 Hz guard 7 dB down) / 1200 Hz; second reversal 40 ms after the far one | SPEC-CHECK |
| L1 / L2 | 150 Hz grid, 900, 1200, 1800 and 2400 Hz left out, L1 6 dB above L2 | SPEC-CHECK |
| S, S-bar, PP | S alternates 0/90°, S-bar 180/270°; PP 288T, period 48 | SPEC-CHECK |
| J, J′ | 0x0991 (4-point TRN), 0x0D91 (16-point), J′ 0xF991, differential | SPEC-CHECK |
| MP | type 0, 88 bits, CRC 0x8408 over the information bits without the start bits | SPEC-CHECK |
| E, B1 | E = 20 ones; B1 = one data frame of scrambled ones, the last of a superframe | SPEC-CHECK |
| Not implemented | symbol rates above 2400 baud, pre-emphasis 1-10, power reduction, non-linear encoder, retrain | to do |

## WM8731 (`firmware/rp2350/src/codec_wm8731.c`)

| Register | Value | Meaning |
| --- | --- | --- |
| R7 format | 0x042 | Master, 16-bit, I2S |
| R8 sampling | 0x00D | USB mode (12 MHz MCLK), BOSR 0, SR 0011 = 8 kHz ADC and DAC |
| R6 power | 0x072 then 0x062 | Mic, oscillator and CLKOUT off; outputs enabled after activation |
| R4 analog | 0x012 | DAC to output, line input to ADC, mic muted |
| R0/R1 | 0x017 | Line input 0 dB |
| I2C address | 0x1A | CSB low |

## Call progress

| Item | Value |
| --- | --- |
| Dial tone, EU/Sweden | 425 Hz continuous |
| Ringback, EU | 425 Hz, 1 s on / 4 s off |
| DTMF detector | 205-sample Goertzel blocks, 2 blocks to confirm, twist ≤ 8 dB |
| Pulse dialling | breaks of 20–150 ms, digit end after 250 ms make, hang-up after 400 ms break |
