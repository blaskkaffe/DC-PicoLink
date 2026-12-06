# Line interface hardware (Milestone 1)

The device plays the part of the telephone exchange. The Dreamcast's modem is
the "subscriber": it needs loop current and a dial tone, it dials, and our
modem answers. No ring generator is needed because the Dreamcast always calls.

**Never connect this circuit to a real phone line or wall socket.** It
supplies line voltage itself.

This design has not been built yet. Values are a starting point to verify on
the bench.

## Block diagram

```
                 +24 V (boost from 5 V)
                    |
             [LM317 constant current, 25 mA]
                    |
   Dreamcast   TIP o----------+----------------------------+
   modem             |        |                            |
   (RJ11)            |      [opto LED]--> hook detect      C1 2.2 uF / 100 V film
                     |        |                            |
               RING o--------[2N7000 feed switch]--GND    T1 600:600 transformer
                                    ^                      |
                                 GP15                  secondary
                                                           |
                                                     op-amp hybrid
                                                    /            \
                                            codec LINEIN      codec LOUT
                                                    \            /
                                                 WM8731 (I2S master, 8 kHz)
                                                           |
                                                       RP2350 (Pico 2)
```

## 1. Loop feed

| Part | Value | Notes |
| --- | --- | --- |
| Boost module | MT3608 or similar, set to 24 V | From the 5 V USB supply |
| U1 | LM317 (TO-92 LM317L is enough) | Wired as a current source |
| R1 | 51 ohm | Sets I = 1.25 V / R1 ≈ 25 mA |
| Q1 | 2N7000 N-MOSFET | Low-side switch in the RING return, gate from GP15 via 100 ohm, 100 k pull-down |

**PAL consoles:** DIY line voltage inducers for European Dreamcasts use 18 V
instead of 9 V (docs/dreamcast-notes.md). With nothing connected this feed
sits at about 21 V, which covers both; check it in build stage 3.

The LM317 current source has a high AC impedance, so it feeds DC without
loading the audio (it acts like the inductor in a real exchange's feed
bridge). A Dreamcast modem off-hook drops roughly 6–10 V at 25 mA, which
leaves enough headroom at 24 V.

Q1 lets the firmware drop loop current for about 600 ms after a call ends.
Many modems treat that as "the far end hung up". If you leave Q1 out, tie
RING to ground and the firmware still works.

## 2. Hook detection (and pulse dialling)

| Part | Value | Notes |
| --- | --- | --- |
| U2 | PC817 optocoupler | LED in series with the loop |
| D1 | 1N4148 | Reverse-parallel across the LED (protects it if polarity flips) |
| R2 | 10 k pull-up to 3.3 V | On the transistor side, or use the RP2350's internal pull-up |

Transistor output to GP14. Current flowing = Dreamcast off-hook = GP14 low.
The firmware debounces the input, detects hang-up (> 400 ms without current)
and counts dial pulses (20–150 ms breaks).

## 3. Audio coupling and hybrid

| Part | Value | Notes |
| --- | --- | --- |
| C1 | 2.2 µF, 100 V film | Blocks the DC from the transformer |
| T1 | 600:600 audio isolation transformer | Any small telephone-type transformer |
| U3 | MCP6002 (or TLV9062), dual rail-to-rail op-amp, 3.3 V | |
| R3 | 600 ohm (620 is fine) | Series resistor between the TX buffer and T1 |
| R4–R7 | 10 k | Difference amplifier |
| Bias | 2 × 10 k divider from 3.3 V, 10 µF to ground | Mid-rail reference for both op-amps |
| AC caps | 10 µF on codec LOUT and LINEIN | |

Hybrid (two-wire to four-wire):

```
  codec LOUT --C--+--[U3A buffer]--+--[R3 600]--+-- T1 secondary --- Vref
                                   |             |
                                   |  (Vtx)      +-- (Vline)
                                   |             |
                                   +--[R 20k]--+ |
                                               | |
                          U3B difference amp:  Vrx = Vline - Vtx/2  --C--> codec LINEIN
```

With the line at roughly 600 ohm, Vline is about half of Vtx when only we are
talking. Subtracting Vtx/2 cancels most of our own signal (typically 10–20 dB).
That is plenty for V.22bis, which separates the two directions by frequency
anyway. For V.32bis and V.34 (Milestones 2 and 3) a digital echo canceller
removes the rest, so the analog hybrid only needs to be reasonable.

## 4. Codec (WM8731)

Any WM8731 board that exposes these pins:

| WM8731 pin | Connect to |
| --- | --- |
| XTI/MCLK | GP21 (12.000 MHz from the RP2350 crystal) |
| BCLK | GP11 |
| ADCLRC | GP12 |
| DACLRC | leave unconnected (same clock as ADCLRC in this mode), or tie to ADCLRC if the board requires it |
| ADCDAT | GP10 |
| DACDAT | GP13 |
| SDIN / SCLK | GP2 / GP3 (I2C1) |
| CSB | GND (I2C address 0x1A) |
| MODE | GND (2-wire control) |
| LLINEIN | hybrid receive output |
| LOUT | hybrid transmit input |

The codec is the I2S clock master in USB mode (12 MHz MCLK, exact 8 kHz).
GP10–GP12 must stay consecutive because the PIO program reads them as a group.

## 5. Link to the ESP32-S3

| RP2350 | ESP32-S3 (defaults) |
| --- | --- |
| GP4 (UART1 TX) | GPIO18 (RX) |
| GP5 (UART1 RX) | GPIO17 (TX) |
| GND | GND |

921600 baud, 3.3 V logic on both sides. To capture audio for analysis,
disconnect the ESP32-S3 and put a 3.3 V USB-serial adapter on GP4/GP5
instead (see `tools/capture.py`).

## Levels

The defaults are -12 dBFS modem transmit and -13 dBFS dial tone. With a
1 Vrms full-scale codec output and the 600 ohm divider, that puts roughly
-16 dBm on the line, close to what a real exchange delivers. The Dreamcast
sends around -10 to -12 dBm, which arrives near -14 dBFS at the codec. If
captures show clipping or very low levels, adjust `codec_set_input_gain_db()`
or the transmit level (`LINK_KEY_TX_LEVEL_DB10`).
