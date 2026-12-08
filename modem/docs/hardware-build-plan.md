# Hardware build plan

> **First build the USB modem (docs/usb-modem.md):** one RP2350 and about 15 parts, tested
> with DreamPi or PicoLink's ESP32. This plan is for the codec build, the fallback if the
> PWM/ADC front end turns out not to be good enough.

Build in stages on a breadboard or perfboard first. Each stage ends with a
check you can do with a multimeter, an ordinary phone or the capture tool,
so a fault is found in the stage that caused it. Make a PCB only after
stage 6 works.

Circuit details are in docs/hardware.md; this is the order of work.

## Parts list

| Qty | Part | Notes |
| --- | --- | --- |
| 1 | Waveshare RP2350-Zero | In place of PicoLink's RP2040-Zero in the zero-stack (pin map: docs/hardware.md §0) |
| 1 | ESP32-S3 SuperMini | The zero-stack's ESP32; the modem link is on its GPIO43/44 |
| — | 30 AWG wire-wrap wire or 1 mm ribbon, Kapton tape | For the Zero's pads underneath (GP17-25) |
| 1 | WM8731 codec breakout | Must expose MCLK, BCLK, ADCLRC, ADCDAT, DACDAT, SDIN/SCLK, LINEIN, LOUT |
| 1 | MT3608 boost module | Set to 24 V before connecting anything |
| 1 | LM317L (or LM317) + 51 Ω resistor | 25 mA current source |
| 1 | PC817 optocoupler + 1N4148 + 10 kΩ | Hook detection |
| 1 | 2N7000 + 100 Ω + 100 kΩ | Loop feed switch (optional) |
| 1 | 600:600 Ω audio transformer | Small telephone type |
| 1 | 2.2 µF 100 V film capacitor | DC block |
| 1 | MCP6002 (or TLV9062) dual op-amp | 3.3 V rail-to-rail hybrid |
| — | Resistors 600 Ω (620 Ω), 10 kΩ ×6, 20 kΩ; capacitors 10 µF ×4 | Hybrid and bias |
| 1 | RJ11 socket + short phone cable | To the Dreamcast |
| 1 | 3.3 V USB-serial adapter | Capture and debugging |
| 1 | Any analog telephone | Stage 4 test |
| — | Multimeter; a scope or logic analyser is useful for stages 3 and 7 | |

## Stage 1: the RP2350-Zero alone (no circuit, not stacked yet)

1. Solder the wires to the pads underneath (GP17-25) now, while the back is
   reachable; label them.
2. Build the firmware (README) and flash `dcmodem_fw.uf2`.
3. Connect the USB-serial adapter: adapter TX → GP0, adapter RX ← GP1, GND. Run
   `python3 tools/capture.py /dev/ttyUSB0 --seconds 5 --out t`.
4. **Check:** HELLO appears, then "CODEC NOT RESPONDING" (expected without a
   codec), and the RGB LED is red. GP21 shows 12 MHz on a scope, if you have one.

## Stage 2: codec

1. Wire the WM8731 board (pins in docs/hardware.md §4). MODE and CSB to GND.
2. **Check:** capture prints "codec ok".
3. Loop LOUT to LINEIN through a 10 kΩ / 10 kΩ divider. With the audio tap on,
   capture 10 s while nothing happens: `t_rx.wav` should be near-silent
   (codec noise only). Then lift GP14 to GND briefly (fakes off-hook):
   `t_rx.wav` now contains the 425 Hz dial tone looped back.

## Stage 3: loop feed (no Dreamcast yet)

1. Set the MT3608 to 24 V **before** connecting it.
2. Build the LM317 current source, opto and (optionally) the 2N7000 switch.
3. **Check, on-hook:** about 21 V across TIP/RING with nothing connected.
   **PAL consoles need at least about 18 V here.**
4. **Check, off-hook:** put a 300 Ω resistor across TIP/RING: about 25 mA
   flows (7.5 V across the resistor) and GP14 goes low.
5. Pulse the resistor on and off by hand: capture shows OFFHOOK, and ONHOOK
   after 0.4 s with it removed.

## Stage 4: audio path and hybrid, with an ordinary phone

1. Build the transformer, DC-block capacitor and op-amp hybrid; connect to the
   codec.
2. Plug in an analog phone. **Check:** lift the handset, hear the dial tone;
   dial digits, see DIGIT events; after 2 s hear ringback, the answer tone,
   then the V.32bis AC buzz for 3 s, then V.22bis hiss.
3. Balance the hybrid: with the phone off-hook and silent, capture a call;
   `t_rx.wav` during the answer tone shows how much of our own signal leaks
   back. Aim for -10 dB or less relative to `t_tx.wav` (adjust the 20 kΩ
   resistor; a trimmer helps).

## Stage 5: the Dreamcast

1. Plug in the Dreamcast; set dialling to tone, any number (e.g. 555), dial
   tone detection as the game requires.
2. Capture a full call:
   `python3 tools/capture.py /dev/ttyUSB0 --seconds 40 --out dc1`.
3. **Expected:** DIALED → ANSWER_TONE → TRAINING → CONNECT 14400 V.32bis,
   then garbage on the line (PPP with nobody answering it; no ESP yet).
4. Send back `dc1_rx.wav`, `dc1_tx.wav`, `dc1_clean.wav`, `dc1_events.txt`.
   If it stops before CONNECT, the last state says which SPEC-CHECK items to
   look at.
5. Repeat with V.8 on (`LINK_KEY_V8_ENABLE`; easiest via the ESP config in
   stage 6). With V.8 the console offers V.34: the capture of that call is the
   first real data for Milestone 3.

## Stage 6: ESP32-S3 and the internet

1. Configure Wi-Fi in `idf.py menuconfig` (DNS defaults are the Dreamcast Live
   servers), flash the SuperMini, then stack it under the Zero as PicoLink's
   hardware/ESP32.md describes, with GP0↔GPIO43 and GP1↔GPIO44 soldered as well
   (never GP2 or GP27: those are the codec's I2C).
2. **Check:** the ESP log shows the modem HELLO; a call ends with
   "PPP up: Dreamcast is 192.168.167.2"; the Dreamcast browser loads a page.
3. If the game refuses to connect after CONNECT: try
   `CONFIG_DCM_PPP_REQUIRE_PAP` with the login set in the game; note whether
   the console tried V.42 (it appears as a short burst of bytes before PPP in
   the capture).

## Stage 7: measurements to send back

- Line levels: peak values in `dc1_rx.wav` (Dreamcast signal) and the echo level.
- Echo delay from the events file ("echo delay N").
- CPU load: duty cycle on GP24 during a V.32bis call.
- Rates reached, and any game that does not connect.

## Stage 8: PCB (after stage 6 works)

- One board under the zero-stack (like PicoLink's stack PCB): WM8731, line
  interface, RJ11, with pads for the Zero's GP17-25 and GP2/GP27. Or, later, the
  RP2350 directly with everything else. Keep the 24 V section and the RJ11 at one
  edge, away from the codec's analog inputs.
- Add test points: TIP/RING voltage, GP22 (hook), GP24 (load), I2S, the link.
- Leave footprints for a hybrid trimmer and for a second-order low-pass on
  LINEIN.
- `firmware/rp2350/src/board.h` holds every pin assignment; it already avoids
  every pin PicoLink's zero-stack uses (`sim/test_pinmap.c`).

## Safety

Never connect this device to a real phone line or wall socket: it supplies
line voltage itself, and it has none of the isolation and protection a
connection to the public network requires.
