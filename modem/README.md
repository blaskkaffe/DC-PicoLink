# dcmodem — a Dreamcast dial-up server without a USB modem

> **Experimental branch of DC-PicoLink.** This folder is self-contained: it has
> its own firmware (RP2350 + ESP32-S3), pin map and tests, and does not change
> PicoLink's firmware or CI. Nothing here has run on hardware yet.
> License: MIT, as the rest of DC-PicoLink (see the Licensing note below for the
> spandsp reference). Start with `docs/hardware-build-plan.md` and `make test`.

One small board that the Dreamcast's built-in modem dials into directly. It
supplies line voltage and dial tone, answers as a modem, and routes the
Dreamcast's PPP connection to the internet over Wi-Fi. It replaces DreamPi's
Raspberry Pi, USB voice modem and line voltage inducer.

```
Dreamcast modem ──RJ11──> line interface ──> codec ──I2S──> RP2350 (modem DSP)
                                                               │ UART link
                                                            ESP32-S3 (PPP server, NAT, Wi-Fi)
```

## Two builds

- **USB modem (the first hardware target): `firmware/rp2350-usb`, docs/usb-modem.md.** One
  RP2350 with about 15 parts and no codec: PWM out, its own ADC in, an LM317 for loop current.
  It looks like a USB voice modem to DreamPi or to DC-PicoLink's ESP32, so either can test
  it unchanged. Later the same RP2350 replaces the RP2040 in PicoLink's zero-stack (its
  pins are already chosen from the stack's free ones).
- **Codec build (the fallback if the ADC/PWM front end is not good enough):
  `firmware/rp2350` + `firmware/esp32s3`.** A WM8731 codec and an op-amp hybrid, with a UART
  link to an ESP32-S3 that does PPP and NAT (docs/hardware.md).

The modem itself (`lib/`) is the same in both.

## Status: Milestone 2 (V.32bis, 14.4 kbit/s) + Milestone 3 first stage (V.34 at 2400 baud)

| Part | State |
| --- | --- |
| V.32bis answer modem, 4800–14400 bit/s, echo canceller, trellis/Viterbi | Done, tested in simulation |
| Automode: answer tone → V.32bis → V.22bis fallback | Done, tested in simulation |
| V.22bis / V.22 (2400 / 1200 bit/s) | Done, verified against spandsp, tested |
| V.8 negotiation (needed for V.34) | Done, tested; off by default until tried on hardware |
| Call control: loop, dial tone, DTMF + pulse, ringback, answer, hang-up | Done, tested in simulation |
| USB modem firmware (AT commands, voice mode, PWM/ADC front end) | Compiles, ~105 KB RAM with V.34; simulated end to end with DreamPi's and PicoLink's command sequences (V.32bis 14400, V.34 16800–19200 through the PWM/ADC model without a hybrid); not run on hardware yet |
| RP2350 firmware, codec build | Compiles (Pico SDK 2.1.1), ~100 KB RAM; not run on hardware yet |
| ESP32-S3 firmware (Wi-Fi, PPP server, NAT, flow control) | Compiles (ESP-IDF 5.3.2); not run on hardware yet |
| Line interface hardware | Designed (docs/hardware.md), not built yet |
| Milestone 3: V.34 | 2400 baud both ways, 2400–21600 bit/s: start-up and data mode done, tested in simulation (loopback, USB/AT path, virtual bench); on with `AT+MS=V34`; higher symbol rates (up to 33600) to do |
| Milestone 4: V.42 error correction | Planned; the Dreamcast uses it with real modems (docs/dreamcast-notes.md) |
| System smoke test | Whole device with hardware models: passes for V.32bis, V.22bis and V.8 callers (docs/smoke-test.md) |
| Hardware build plan | Eight staged steps with checks (docs/hardware-build-plan.md) |

**Not yet tested against a real Dreamcast.** Two copies of the same code
talking to each other cannot catch a misread detail of the ITU texts.
Everything that could be checked against an independent implementation
(spandsp) has been; the rest is listed in `docs/spec-verify.md` for the first
captures to settle. See `CHANGES.md` for what Milestone 2 corrected in
Milestone 1.

### Simulation results (`make test`, about a minute)

- V.22bis: 81/81 line conditions, 50/50 stress runs, 5-minute call with 0
  byte errors.
- V.32bis at 14400: 54/54 conditions (SNR 32–45 dB, ±100 ppm, hybrid echo
  up to -6 dB arriving 60–200 samples late), 50/50 stress runs, 5-minute call
  with 0 byte errors in 65,532 bytes each way.
- V.32bis on poor lines falls back cleanly: 14400 down to about 30 dB SNR,
  then 12000 / 9600 / 7200 / 4800 down to 15 dB, still error-free.
- V.8: all capability combinations, down to 12 dB SNR and with echo as loud
  as the far signal.
- End-to-end calls: a fake Dreamcast lifts the line, dials (DTMF, pulse or
  blind), connects at 14400 V.32bis (or V.22bis when it is V.22bis-only, or
  after V.8), exchanges data and hangs up.
- CPU on a desktop core: V.22bis 0.11 %, V.32bis 0.37 %.

## Layout

```
lib/        portable modem library (C11, no OS, no hardware)
  v22bis.*    V.22bis/V.22 data pump
  v32bis.*    V.32bis data pump (tables in v32bis_tables.h)
  echo.*      near-end echo canceller
  fsk.*, v8.* V.21 FSK and V.8 negotiation
  v34_info.*  V.34 Phase 2: INFO frames and 600 bit/s DPSK
  v34_data.*  V.34 data mode: framing, shell mapping, trellis, precoder, Viterbi
  v34.*       V.34 start-up (phases 2-4) and the data pump
  linectl.*   line controller: hook, dial tone, digits, answer, data FIFOs
  tones.*     tone generators, DTMF detector
  async.*     start-stop framing (V.14)
  link.*      framed RP2350 <-> ESP32-S3 protocol
  spsc.h      lock-free single-producer/single-consumer ring (cross-core safe)
  dsp.*       NCO, Goertzel, biquads, RRC
sim/        host simulations, tests, offline replay of recordings
tools/      capture.py: record line audio from the board
firmware/
  rp2350/     modem MCU (Pico SDK)
  esp32s3/    network MCU (ESP-IDF)
docs/       hardware + build plan, Dreamcast notes, link protocol, bring-up, smoke test,
            spec checklist, Option A merge plan, V.34 plan
```

## Build

Host tests:

```
make test
```

RP2350-Zero (the board in DC-PicoLink's zero-stack; pins in docs/hardware.md §0):

```
cd firmware/rp2350 && mkdir build && cd build
PICO_SDK_PATH=/path/to/pico-sdk cmake .. && make -j
# flash dcmodem_fw.uf2: hold BOOT while plugging in
```

`sim/run_tests.sh firmware/rp2350/build` also runs the cycle-level check of
the link's PIO UART on the generated program.

ESP32-S3:

```
cd firmware/esp32s3
idf.py set-target esp32s3
idf.py menuconfig      # dcmodem → Wi-Fi SSID/password, DNS server, pins
idf.py build flash monitor
```

Then follow `docs/bringup.md`.

## Design notes

- **Reliability first.** The DSP core runs no interrupts and polls DMA rings,
  so nothing can delay it. A watchdog reboots it if it ever stalls. Every
  cross-core path is a lock-free single-producer/single-consumer ring.
- **Latency.** 5 ms audio blocks, about 15 ms of audio buffering in each
  direction. Bytes go to the link as soon as they arrive. The network side
  keeps at most about 1 s of data queued for the 2400 bit/s line instead of
  letting a deep buffer build up.
- **Robust receivers.** Fast square-law timing acquisition, relative carrier
  loss detection, re-acquisition on level jumps, normalized LMS with
  adaptation frozen during periodic training patterns, timing loops without
  integrator wind-up, and V.14 async resync. Each fixed a failure the stress
  tests found.
- **Rate from measured quality.** V.32bis picks its rate from training MSE plus
  measured residual echo, so a poor line connects slower instead of failing.

## Licensing note

spandsp (LGPL-2.1) was used only as a reference to verify protocol details.
`lib/v32bis_tables.h` holds the V.32bis constellation coordinates defined by
the ITU-T standard, extracted from spandsp's tables by
`tools/gen_v32_tables.py`; no spandsp code is included.
