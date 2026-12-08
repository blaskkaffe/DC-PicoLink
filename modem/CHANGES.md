# Changes

## USB modem build: RP2350, PWM out, ADC in, no codec

- **`firmware/rp2350-usb`**: the RP2350 is a USB voice modem (TinyUSB CDC-ACM, `cafe:4dc6`)
  for DreamPi or DC-PicoLink's ESP32 USB host, and drives the Dreamcast's line itself.
  Pins are from the zero-stack's free ones (GP0 hook, GP1 feed, GP2 PWM, GP27 ADC).
- **`lib/pwmfe.c`**: codec-less front end.
  - Out: 240 kHz PWM with interpolation and second-order noise shaping (~100 dB in band, simulated).
  - In: 480 kHz ADC through a CIC and an FIR to 8 kHz (~65 dB with 2 LSB ADC noise).
- **`lib/atmodem.c`**: the AT command set DreamPi and PicoLink use.
  - Commands: ATZ0, AT&F0, ATE0W2, FCLASS=8, VLS, VSM, VTX with DLE digits and DLE ETX, ATA,
    +++ with guard time, ATO, ATH0.
  - Lines: DCD by CDC notification; DTR hangs up after 2 s (dreampi.py closes the port between
    CONNECT and pppd).
  - Status: ATI1/ATI2 show the line state and the last events.
- **`lib/linectl`**: `host_control` mode.
  - The host plays the dial tone and decides when to answer.
  - DTMF and pulse digits are reported.
  - Our own dial tone is filtered out before DTMF detection (no hybrid).
- **Tests:**
  - `sim/test_pwmfe.c`: the front end.
  - `sim/test_atmodem.c`: AT commands, read back with PicoLink's own `usbmodem_model.h` parsers.
  - `sim/test_usbmodem.c`: whole calls through the AT layer, the PWM/ADC models and the minimal
    circuit's echo. V.32bis 14400, V.22bis and pulse dialling, DreamPi's and PicoLink's sequences.
- docs/usb-modem.md (circuit, bring-up order) and `tools/usbmodem_test.py` (DreamPi's voice-mode
  steps for bring-up).
- `sim/fake_dc.c`: the fake Dreamcast, shared by the simulations.

## Pin map: RP2350-Zero in DC-PicoLink's zero-stack

- `firmware/rp2350/src/board.h` now targets a Waveshare RP2350-Zero in place of the
  RP2040-Zero in PicoLink's zero-stack, on the pins PicoLink leaves free: link GP0/GP1
  (over the SuperMini's GPIO43/44), codec I2C GP2/GP27, and I2S, MCLK, hook, feed and the
  load pin on the pads underneath (GP17-24). The RGB LED (GP16) shows the line state.
  Build target `waveshare_rp2350_zero`; the old Pico 2 map does not fit that board.
- The link is a PIO UART (no hardware UART has RX on GP0), checked cycle by cycle by
  `sim/pio_uart_sim.py` (ESP32 at +-3 % baud, back-to-back bytes, framing errors, a break,
  the ESP32's 115200 boot log). The ESP32 transmits on the pin over the RP2350's input,
  so nothing drives against its ROM boot log.
- ESP32-S3: link on UART1 TX GPIO43 / RX GPIO44; console on the USB socket.
- The modem's PIO use moved to PIO2, leaving PIO0/PIO1 to PicoLink for the merge.
- `sim/test_pinmap.c` checks the map against PicoLink's zero-stack pins, the RP2350's pin
  functions and the stack geometry.

## Milestone 3 (first slice), fact-check, smoke test, build plan

### New

- **V.34 Phase 2 INFO layer** (`lib/v34_info.*`): INFO0, INFO1c, INFO1a frames,
  CRC, sliding-window framer and the 600 bit/s DPSK modem. CRC checked
  bit-exact against spandsp's own code (`make oracle SPANDSP=...`).
- **System smoke test** (`sim/smoke_system.c`, docs/smoke-test.md): the whole
  device with hardware models, byte-accurate UART link and the ESP32-S3's
  queueing; game traffic, download, redial and line-cut scenarios.
- **Hardware build plan** (docs/hardware-build-plan.md): parts list and eight
  build stages, each with its own check.
- **Dreamcast fact-check** (docs/dreamcast-notes.md), with sources.

### Corrections from the fact-check

- A PAL console has the 33.6k (V.34) Conexant modem; the line feed must give
  at least about 18 V on-hook for PAL. Documented; the 24 V design gives ~21 V.
- DNS defaults are now the Dreamcast Live servers DreamPi uses
  (46.101.91.123, 209.50.50.129).
- DreamPi requires a PAP login and accepts any; `CONFIG_DCM_PPP_REQUIRE_PAP`
  added as a fallback (lwIP can only accept one fixed login).
- **V.42 is a gap**: the Dreamcast negotiates V.42/V.42bis with DreamPi. Now
  planned as Milestone 4.

### Fixes from the smoke test

- ESP32-S3: frame-aware priority queueing (small PPP frames first, 512-byte
  bulk queue). Game round trips during a download: from ~4 s to 300 ms.
- ESP32-S3: in-flight cap follows the line rate (~150 ms of line time).
  V.22bis round trips under load: from 1.3 s to 0.5 s.
- Simulator: the line model warns if its bulk delay is too small for the
  clock offset (this had silently corrupted a run).

### Fixes during V.34 work

- The INFO framer must test every bit position: real INFO1c payloads contain
  the sync pattern.

## Milestone 2 (V.32bis) and Milestone 3 groundwork (V.8)

### New

- **V.32bis data pump** (`lib/v32bis.*`): 4800 / 7200 / 9600 / 12000 / 14400 bit/s,
  8-state trellis code with Viterbi decoding, full start-up handshake
  (AA/AC/CA/CC, S, SN, TRN, R1/R2/R3, E, B1). Rate is chosen from the
  measured line quality, including residual echo.
- **Echo canceller** (`lib/echo.*`): NLMS, 64 taps behind an automatically
  measured bulk delay of up to 512 samples, so the firmware's ~15 ms audio
  path is covered without spending taps on it. Reused by V.34.
- **Automode in the line controller**: answer tone, then V.32bis; if no V.32
  caller replies within 3 s, V.22bis. The answer tone moved from the V.22bis
  module to the line controller.
- **V.21 FSK and V.8** (`lib/fsk.*`, `lib/v8.*`): ANSam, CM/JM/CJ, modulation
  negotiation. Optional in the line controller (`v8_enable`, off by default).
  A caller that does not speak V.8 falls back to automode. V.34 needs this.
- Tests: `test_v32`, `test_v8`, and end-to-end calls with V.32bis, V.22bis-only
  and V.8 callers. `make test` runs all of it.

### Step 1 corrections and findings

1. **V.22bis verified against an independent implementation.** Constellation,
   phase table, bit order, scrambler taps, the 64-ones rule and all handshake
   timings were checked against spandsp's V.22bis. Everything matched, so the
   Milestone 1 modem needed no protocol changes.
2. **Without automode, a V.32bis caller (like the Dreamcast's modem) would
   only ever have connected at 2400 bit/s.** Milestone 1 answered straight
   into V.22bis. The line controller now offers V.32bis first.
3. **V.22bis receiver re-acquisition.** A weak signal followed by a strong one
   (for example V.32 AC leaking into the band, then real V.22bis) left the
   receiver trained on the wrong signal. It now re-acquires on a 6 dB level
   jump. This was found through the automode fallback tests.
4. **The simulator understated quality with clock offset.** Its cubic
   interpolator was only good to about -25 dB near 3 kHz. With a windowed-sinc
   interpolator, clock offset costs nothing measurable. Milestone 1's results
   were pessimistic, not optimistic.
5. **Line states renumbered**: `ANSWER_TONE` was added before `TRAINING`
   (affects the state value in STATUS frames; see docs/link-protocol.md).
6. **Hardware: the hybrid matters more now.** V.32bis shares the band in both
   directions, so the echo canceller has to remove the hybrid's leakage. Aim
   for -10 dB or better from the analog hybrid (docs/hardware.md). Echo as
   strong as the far signal still works, at a lower rate.

### Bugs found by the new tests and fixed during development

- Phase-reversal detection missed reversals that fell inside a detector block.
- S was assumed to sit at 1200/2400 Hz; it actually splits between 1800 Hz
  and 600/3000 Hz.
- E could be found inside a rotated R word; E is now word-aligned.
- The echo canceller kept adapting while the far end started talking, which
  knocked its taps off. It now freezes after training and only tracks slowly
  in data mode. This raised data-mode SNR from about 20 dB to 33 dB.
- Echo-delay estimation on the periodic S signal gave false peaks; it now
  uses TRN.
- The receiver's first symbols after entering data mode produced garbage
  bytes; they fall in B1 and are now discarded.
- **Echo canceller float drift.** Its running input-energy sum drifted over
  millions of samples, which would have corrupted adaptation in long calls
  once our side went quiet. It is now recomputed exactly every 64 samples.
  Found while building the replay tool.

### Capture and replay for V.32bis

The audio tap now also records the echo-cancelled input
(`capture.py` writes `*_clean.wav`). Replaying that file with
`replay --clean` reproduces what the board's receiver saw. Replaying the raw
input cannot work for V.32bis: the replayed side's echo canceller does not
know what the board actually sent, and a residue changes its rate decision.
The firmware also logs the measured echo delay ("echo delay N").
