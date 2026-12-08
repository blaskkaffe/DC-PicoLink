# USB modem build: one RP2350, a few parts, no codec

The first hardware goal. An RP2350 plugs into USB and looks like a USB voice modem. On the
other side, a handful of parts connect it to the Dreamcast's built-in modem:

- PWM out, through two RC stages.
- The RP2350's own ADC in.
- An LM317 for loop current.
- One transistor for hook detection.

There is no codec, no transformer and no hybrid; the digital echo canceller does the hybrid's job.

It plugs into either host:

- **A computer running DreamPi**: `dreampi.py` uses it like its usual USB modem (the same AT
  commands, voice mode, dial tone, DLE digits, ATA).
- **DC-PicoLink's ESP32-S3**, through its USB host port (`esp32/main/usbmodem.c`, built with
  `sdkconfig.modem`).

USB is the easiest way to debug the modem. The end goal is the same RP2350 replacing the RP2040
in PicoLink's zero-stack, where it also runs serial, W5500 and SD. The pins below are already
chosen from the ones the stack leaves free.

Start with parts and add more only when a measurement shows the need: the codec build
(`firmware/rp2350`, docs/hardware.md) is the fallback.

**Never connect this to a real phone line or wall socket.** It puts its own 24 V on the line.

## Circuit

```
 USB 5 V ──[MT3608 boost, set to 24 V]──+24V
 +24V ── LM317L IN; OUT ──[51 Ω]── ADJ ────────────────────────┬──────────── TIP ─┐
                                                               │                  │
 GP2 ──[470 Ω]──┬──[470 Ω]──┬──[2.2 µF 100 V film]─────────────┤                  │  Dreamcast
              22 nF        22 nF                               │                  │  (RJ11, the
               GND          GND                                │                  │  middle pair)
                                                               │                  │
 GP27 ──┬──[22 kΩ]──[1 µF 100 V film]──────────────────────────┘                  │
        ├─[100 kΩ]─ 3V3                                                           │
        ├─[100 kΩ]─ GND                                                    RING ──┘
        └─[220 pF]─ GND                                                      │
                                                                          [33 Ω]──┬── GND
 GP0 ── collector  BC547/2N3904  emitter ── GND                                    │
                   base ──[1 kΩ]── RING ───────────────────────────────────────────┘
```

| Part | Value | Job |
| --- | --- | --- |
| Boost module | MT3608, set to 24 V before connecting | Line voltage: about 21 V on-hook (PAL consoles need at least 18 V) |
| LM317L + 51 Ω | 25 mA constant current | Loop current; high AC impedance, so it doesn't load the audio |
| 470 Ω, 22 nF, twice | Two RC stages, 15 kHz | Remove the 240 kHz PWM carrier (to about 9 mV) |
| 2.2 µF, 100 V film | DC block | Transmit audio onto TIP |
| 1 µF, 100 V film + 22 kΩ | DC block, current limit | Line audio to the ADC |
| 100 kΩ + 100 kΩ, 220 pF | Mid-rail bias, anti-alias | Centres the ADC at 1.65 V |
| 33 Ω + BC547 + 1 kΩ | Loop-current sense | 25 mA gives 0.8 V and turns the transistor on: GP0 goes low (internal pull-up) |

About 15 parts plus the boost module.

**Optional, add if needed:**
- **BAT54S on GP27 to 3V3 and GND.** The 22 kΩ already limits the current from the hook
  step (about 1 mA); the diodes are cheap insurance.
- **2N7000 between the 33 Ω and GND**, gate from GP1 (100 Ω in, 100 kΩ to GND). With it the
  firmware can drop the loop current for 600 ms after a call, which tells the Dreamcast the far
  end hung up. Without it, wire the 33 Ω straight to GND.
- **The codec build**, if the measurements below show the ADC or PWM isn't good enough.

## Pins

| GPIO | Signal | Zero-stack note |
| --- | --- | --- |
| GP2 | PWM out (slice 1 A) | Over the SuperMini's GPIO1: don't solder that position through |
| GP27 | ADC in (ADC1) | The only ADC pin the stack leaves free. Over GPIO11: don't solder through |
| GP0 | Hook detect | Over GPIO43: don't solder through |
| GP1 | Feed switch (optional) | Over GPIO44: don't solder through |
| GP17 | DSP load (optional test point) | Pad underneath on the Zero |
| GP16 | RGB LED (Zero) or GP25 (Pico 2) | |

The pins are defined only in `firmware/rp2350-usb/src/board.h`; any GPIO works for PWM, and
GP26–29 for the ADC.

## How it works

- **Out:** 8 kHz samples, FIR-interpolated ×5, then linear ×6 to 240 kHz. A second-order noise
  shaper feeds the PWM (625 steps per period at 150 MHz). Simulated in-band SNR is about 100 dB
  (`sim/test_pwmfe.c`).
- **In:** the ADC runs at 480 kHz into a CIC filter (/30) and an FIR (/2) down to 8 kHz.
  Simulated SNR is about 65 dB with 2 LSB of ADC noise. The CIC has a null at 240 kHz, so
  the PWM carrier drops out.
- **Clocks:** the ADC (48 MHz USB PLL) and PWM (150 MHz system PLL) both come from the
  same crystal, so the 8 kHz rates in and out never drift apart.
- **No hybrid:** the ADC hears our own signal about as loud as the Dreamcast's.
  - **Data mode:** V.32bis's echo canceller removes it.
  - **Dialling:** our dial tone (below 600 Hz) is filtered out before the DTMF detector.
- **Simulated end to end** (`sim/test_usbmodem.c`): DreamPi's and PicoLink's command
  sequences, the AT layer, line control, PWM/ADC, this circuit's echo, and a fake Dreamcast.
  - V.32bis reaches 14400 at 40 dB SNR.
  - V.22bis works.
  - Pulse dialling works too: the digits are reported to the host like DTMF.

## AT commands

The modem answers like the Conexant voice modems DreamPi is used with (`lib/atmodem.h`):

| Command | What it does |
| --- | --- |
| `ATZ0`, `AT&F0`, `ATE0W2` | Reset |
| `AT+FCLASS=8`, `AT+VLS=1`, `AT+VSM=1,8000`, `AT+VTX` | Voice mode. The host's dial tone plays when the Dreamcast lifts the line, and each digit comes back as DLE + digit. DLE ETX ends it. |
| `ATA` | Answer: `CONNECT 14400`, then data. |
| `+++` (1 s guard), `ATO`, `ATH0` | Escape, back online, hang up |
| DTR off for 2 s | Hang up. Not at once: dreampi.py closes the port after CONNECT, and pppd opens it again. |
| DCD | On while connected (pppd waits for it) |

**Debugging over the same port:**
- `ATI1`: line state, rate, DSP time per 5 ms block, ADC peak level, measured echo delay,
  V.32 training MSE.
- `ATI2`: the last 16 line events with timestamps.

## Build and flash

```
cd firmware/rp2350-usb && mkdir build && cd build
PICO_SDK_PATH=/path/to/pico-sdk cmake .. && make -j      # -DPICO_BOARD=pico2 for a Pico 2
```

Hold BOOT while plugging in, then copy `dcmodem_usb.uf2`. The board then shows up as a USB
serial port: `/dev/ttyACM0` on Linux, VID:PID `cafe:4dc6`.

## Bring-up, in order

1. **Board alone.** Open the port with any terminal (`picocom /dev/ttyACM0`).
   - `AT` gives OK.
   - `ATI1` shows `line ONHOOK`; the DSP time should be well under 5000 µs.
   - The LED is dim blue with the port open.
2. **Line feed.** Fit the boost and LM317, nothing else connected.
   - Measure TIP to RING: about 21 V.
   - Plug in an ordinary phone, lift it: about 6–10 V and ~25 mA. GP0 goes low.
   - `ATI2` shows "Dreamcast off-hook".
3. **Audio with the phone.** Run `python3 tools/usbmodem_test.py /dev/ttyACM0`. It does
   DreamPi's voice-mode steps and plays a dial tone.
   - The tone should be heard in the phone.
   - Each key pressed is printed.
   - At the end (Ctrl-C) it prints `ATI1`: the ADC peak should be a few hundred counts,
     never near 2047.
   - With `--answer` and the Dreamcast instead of the phone, it also answers and shows the
     first PPP bytes. That is a whole call without DreamPi.
4. **DreamPi.** Run dreampi.py with the board as its modem, and dial from the Dreamcast.
   - `ATI2` afterwards shows the digits, ANSWER_TONE, TRAINING and CONNECT.
   - `ATI1` shows the rate, echo delay and training MSE.
5. **PicoLink's ESP32.** Plug the board into its USB host port (`sdkconfig.modem` build).
   The web page log shows "USB modem cafe:4dc6 says it is: DC-PicoLink RP2350 soft modem".

Measurements to send back from steps 3 and 4: the `ATI1` and `ATI2` output, the rate reached, and
the voltage at TIP on-hook and off-hook. If the rate stays below 9600 or training fails,
those numbers show where: the ADC level and training MSE for the receive side, and the
Dreamcast's own rate choice for the transmit side. The codec build is the fallback for either.

## What is not done yet

- **V.34 (33.6k), the goal of this build.** V.8 and the V.34 INFO frames exist
  (lib/v8.c, lib/v34_info.c). Still to do, in order:
  1. Tones A/B and line probing.
  2. Phase 3/4 training.
  3. The data mode: shell mapping, 16-state trellis, precoding.

  The plan is in docs/milestone3-v34-plan.md. This front end's simulated ~65 dB is above
  the roughly 40 dB V.34 needs at 33.6k; the hardware measurements will tell.
- **V.42 error correction** (Milestone 4). The Dreamcast asks for it, and works without it.
- **Calling out** (`ATD`, XBAND's `ATX1D`) answers NO CARRIER.
- **The stack version:** this RP2350 also running PicoLink's serial, W5500 and SD firmware,
  with the modem's data on PicoLink's SPI link instead of USB.
