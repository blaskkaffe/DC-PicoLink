# Milestone 3 plan: V.34 (up to 33.6 kbit/s)

## Why bother when V.32bis works

Higher throughput, and also **lower latency**. A 100-byte game packet takes
100 × 10 bits / rate on the wire:

| Modulation | 100-byte packet on the wire |
| --- | --- |
| V.22bis 2400 | 417 ms |
| V.32bis 14400 | 69 ms |
| V.34 28800 | 35 ms |
| V.34 33600 | 30 ms |

## Progress

| Step | Status |
| --- | --- |
| V.8 negotiation | Done, tested (Milestone 2) |
| 1. Phase 2 INFO0 / INFO1c / INFO1a frames and 600 bit/s DPSK | **Done**: `lib/v34_info.*`. CRC bit-exact with spandsp (`make oracle`); full-duplex exchange tested down to 15 dB SNR and with echo as loud as the far signal |
| 1. Tones A/B with phase reversals, round-trip delay | Next |
| 2–6 | Not started |

The Dreamcast fact-check (docs/dreamcast-notes.md) also moved **V.42 error
correction** up: it is now Milestone 4 and should come before steps 5–6,
because a game whose init string demands error correction cannot connect
without it, and V.42 also protects game data against line errors.

## What is already in place

| Piece | Status | Where |
| --- | --- | --- |
| V.8 negotiation (ANSam, CM/JM/CJ) | Done, tested | `lib/v8.*` |
| Echo canceller with measured bulk delay | Done; needs more taps and adaptation at V.34 symbol rates | `lib/echo.*` |
| Timing acquisition, Gardner, T/2 equalizer, PLL | Done for V.22bis/V.32bis; needs non-integer samples per symbol | `lib/v32bis.c` |
| Viterbi framework | Done for the 8-state 2D code; V.34 uses 4D 16/32/64-state codes | `lib/v32bis.c` |
| Line model, regression harness, capture + replay | Done | `sim/`, `tools/` |
| Line controller hand-over after V.8 | Done; V.34 slots in next to V.32bis | `lib/linectl.c` |

## What V.34 adds, in build order

Each step has its own loopback test before the next starts, as for V.32bis.

1. **Phase 2 signals.** INFO0 / INFO1 (600 bit/s DPSK with CRC; done), tones A and B
   with phase reversals, round-trip delay measurement. Small, well defined,
   and the first thing a capture of the Dreamcast will show.
2. **Line probing (L1/L2).** Multi-tone probe and the receiver's channel
   analysis. The result picks the symbol rate (2400, 2743, 2800, 3000, 3200,
   3429 baud), carrier, pre-emphasis and power reduction for INFO1.
3. **Data pump at a fixed symbol rate (2400 baud first).** Superframe and
   mapping-frame structure, shell mapping, 4D 16-state trellis and Viterbi,
   differential encoding, scrambler. Loopback at 2400 baud before anything
   faster.
4. **Phase 3 and 4 training.** S, S̄, PP, TRN, J, J', MP exchange (rates,
   precoder coefficients, trellis choice), E. Echo canceller and equalizer
   training at the chosen symbol rate.
5. **Higher symbol rates and precoding.** Fractional samples per symbol
   (3200 baud = 2.5 samples), the 3-tap precoder, nonlinear encoder,
   32/64-state codes, auxiliary channel.
6. **Optimisation.** Q15 kernels using the Cortex-M33 dual-MAC instructions
   for the filter, equalizer and echo canceller inner loops. Expected cost is
   3–5× V.32bis, which needs fixed point to leave headroom on one core.

## Verification

- spandsp has partial V.34 code (`v34tx.c`, `v34rx.c`, LGPL-2.1) plus table
  generators for the shell map, probe signals, convolutional coders and
  pre-emphasis filters. These serve as a cross-check, the way spandsp's
  V.17 tables checked the V.32bis constellations here. Only standard-defined
  data is copied, never code.
- Captures of the real Dreamcast are essential here. V.34's start-up has many
  more steps than V.32bis, and each one is a place where a misread detail
  stops the call.

## Before starting V.34

Run Milestone 2 on hardware first. The first Dreamcast captures will settle
the V.32bis SPEC-CHECK items (docs/spec-verify.md) and show the real line
SNR and hybrid echo. That decides how much V.34 can realistically reach on
this hardware.
