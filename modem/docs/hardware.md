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
                                 GP23                  secondary
                                                           |
                                                     op-amp hybrid
                                                    /            \
                                            codec LINEIN      codec LOUT
                                                    \            /
                                                 WM8731 (I2S master, 8 kHz)
                                                           |
                                                 RP2350-Zero (PicoLink stack)
```

## 0. Where it goes: the RP2350-Zero in PicoLink's zero-stack

The modem uses an RP2350-Zero (Waveshare; same size and pinout as the RP2040-Zero) in
place of the RP2040-Zero in DC-PicoLink's zero-stack ([../../hardware/ESP32.md](../../hardware/ESP32.md)),
with the ESP32-S3 SuperMini underneath, and only the pins PicoLink leaves free.
`firmware/rp2350/src/board.h` has the map; `sim/test_pinmap.c` checks it against
PicoLink's (`make test`).

| Zero | Modem signal | Where | In the stack (over the SuperMini) |
| --- | --- | --- | --- |
| GP0 | link RX (from the ESP32) | right edge, position 1 | **solder** to GPIO43 (the ESP32's link TX) |
| GP1 | link TX (to the ESP32) | right edge, position 2 | **solder** to GPIO44 (the ESP32's link RX) |
| GP2 | codec I2C SDA (I2C1) | right edge, position 3 | **never** join (GPIO1 under it) |
| GP27 | codec I2C SCL (I2C1) | left edge, position 6 | **never** join (GPIO11, the W5500's MOSI) |
| GP17 | I2S ADCDAT (codec → RP2350) | pad underneath | |
| GP18 | I2S BCLK | pad underneath | |
| GP19 | I2S LRCLK (ADCLRC) | pad underneath | |
| GP20 | I2S DACDAT (RP2350 → codec) | pad underneath | |
| GP21 | MCLK 12 MHz (CLK_GPOUT0) | pad underneath | |
| GP22 | hook detect in | pad underneath | |
| GP23 | line feed switch out | pad underneath | |
| GP24 | DSP load (test point, optional) | pad underneath | |
| GP25 | free | pad underneath | |
| GP16 | the on-board RGB LED, shared with PicoLink | on the board | |

PicoLink keeps all of its zero-stack pins: GP3-8 (link to the ESP32), GP9-13 (the
Dreamcast), GP14, GP15, GP26, GP28 (slot card), GP29 (sense wire).

**The pads underneath (GP17-25)** face the SuperMini in the stack. Solder thin
wires (30 AWG wire-wrap or a 10-way 1 mm ribbon) to them *before* stacking and lead
them out at the side, between the boards, to the codec and line board. Keep the
Kapton tape between the boards ([../../hardware/ESP32.md](../../hardware/ESP32.md)) and the
wires flat under it. The I2S and MCLK wires should stay under ~15 cm with a ground
wire beside them.

**The link** is two straight pairs through both boards (GP0↔GPIO43, GP1↔GPIO44),
the positions PicoLink lists as optional. The ESP32 transmits on GPIO43, where its
ROM also prints the boot log at reset; the RP2350's pin there is an input, so nothing
ever drives against it, and the link's CRC drops the garbage. The ESP32's console
moves to its USB socket (`sdkconfig.defaults`).

**Clashes to know about:**
- The stack PCB ([../../hardware/stack-pcb/README.md](../../hardware/stack-pcb/README.md)) and
  `sdkconfig.stack-pcb` put the W5500 on IO43/IO44/IO1/IO11. The modem link needs
  IO43/IO44: on that PCB, use the W5500 or the modem, not both, and join GP0/GP1 to
  IO43/IO44 (long pins through all three boards).
- PicoLink's USB-modem build (`sdkconfig.modem`) uses GPIO43/44 as the ESP32's console.
  The software modem replaces the USB modem, so the two are not used together.
- Today the RP2350-Zero runs either PicoLink's firmware or this modem firmware, and the
  ESP32 either PicoLink's or `firmware/esp32s3`. The pin map lets one board be wired
  once for both; merging the firmwares is the next step (docs/merge-option-a.md).

## 1. Loop feed

| Part | Value | Notes |
| --- | --- | --- |
| Boost module | MT3608 or similar, set to 24 V | From the 5 V USB supply |
| U1 | LM317 (TO-92 LM317L is enough) | Wired as a current source |
| R1 | 51 ohm | Sets I = 1.25 V / R1 ≈ 25 mA |
| Q1 | 2N7000 N-MOSFET | Low-side switch in the RING return, gate from GP23 via 100 ohm, 100 k pull-down |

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

Transistor output to GP22. Current flowing = Dreamcast off-hook = GP22 low.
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
| BCLK | GP18 |
| ADCLRC | GP19 |
| DACLRC | leave unconnected (same clock as ADCLRC in this mode), or tie to ADCLRC if the board requires it |
| ADCDAT | GP17 |
| DACDAT | GP20 |
| SDIN / SCLK | GP2 / GP27 (I2C1) |
| CSB | GND (I2C address 0x1A) |
| MODE | GND (2-wire control) |
| LLINEIN | hybrid receive output |
| LOUT | hybrid transmit input |

The codec is the I2S clock master in USB mode (12 MHz MCLK, exact 8 kHz).
GP17–GP19 must stay consecutive because the PIO program reads them as a group.

## 5. Link to the ESP32-S3

| RP2350-Zero | ESP32-S3 SuperMini (defaults) |
| --- | --- |
| GP0 (link RX, PIO) | GPIO43 (UART1 TX) |
| GP1 (link TX, PIO) | GPIO44 (UART1 RX) |
| GND | GND (already joined in the stack) |

921600 baud 8N1, 3.3 V logic on both sides. The RP2350 side is a PIO UART (no
hardware UART has RX on GP0); `sim/pio_uart_sim.py` checks it cycle by cycle.
To capture audio for analysis without the ESP32-S3 (a Zero on its own, before
stacking), put a 3.3 V USB-serial adapter on GP0 (adapter TX) and GP1 (adapter RX)
instead (see `tools/capture.py`).

## Levels

The defaults are -12 dBFS modem transmit and -13 dBFS dial tone. With a
1 Vrms full-scale codec output and the 600 ohm divider, that puts roughly
-16 dBm on the line, close to what a real exchange delivers. The Dreamcast
sends around -10 to -12 dBm, which arrives near -14 dBFS at the codec. If
captures show clipping or very low levels, adjust `codec_set_input_gain_db()`
or the transmit level (`LINK_KEY_TX_LEVEL_DB10`).
