# System smoke test

`build/smoke_system [v32|v22] [v8]` runs the whole device in simulation: the
real line controller and modems, the real link protocol and flow control,
and models of the chosen hardware around them. `make test` runs it for
V.32bis, V.22bis and V.8 callers.

## What is modelled

| Part | Model |
| --- | --- |
| Dreamcast | Fake console: off-hook, waits for dial tone, DTMF dials, V.32bis or V.22bis caller (optionally V.8 first), -10 dBFS transmit, its own hybrid echo at -12 dB |
| Line | 1 dB cable loss, 50 dB SNR, ±60 ppm clock offset between the console's crystal and the codec's |
| Line interface | Coupling capacitor + transformer high-pass (200 Hz and 120 Hz poles), codec DAC/ADC filters (3.7 kHz), dispersive hybrid echo about -14 dB, 16-bit codec |
| Firmware audio | 5 ms blocks, transmit written 120 samples ahead of the DMA (as `audio.c`) |
| RP2350 core 0 | The real `line_process()` |
| RP2350 core 1 | Same logic as `main.c`: line FIFOs ↔ link frames, events, CREDIT every ≥ 20 ms |
| UART | 921600 baud, byte-accurate rate limit, real `lib/link.c` framing in both directions |
| ESP32-S3 | Same logic as `main.c`: frame-aware priority/bulk queues, in-flight cap of about 150 ms of line time |
| Application | Echo server for game packets; a bulk download source that only writes when there is room (like TCP) |

## Scenarios and results

| Scenario | V.32bis | V.22bis | V.32bis via V.8 |
| --- | --- | --- | --- |
| Connect | 12000–14400 | 2400 | 12000–14400 |
| 1. Game traffic (60-byte packets every 100 ms, echoed) | RTT 160 ms, steady | RTT 245 ms | RTT 160 ms |
| 2. Same, during a download | RTT 300 ms, download complete and in order, 0 drops | RTT 505 ms, complete, 0 drops | as V.32bis |
| 3. Hang up and redial, 3 calls | all connect | all connect | all connect |
| 4. Line cut for 4 s mid-call | NO CARRIER, loop break, reconnect | same | same |

## What the smoke test found and fixed

1. **ESP32-S3 queueing (real design flaw).** One shared 1 KB buffer let a
   download push game packets back by about 4 s and drop many. Now PPP output
   is split into whole frames: small frames go to a priority queue that is
   always sent first, large frames to a 512-byte bulk queue.
2. **In-flight cap (real design flaw).** A fixed 256-byte cap is about 1 s at
   2400 bit/s. It now follows the connected rate (about 150 ms of line time,
   at least 64 bytes). V.22bis round trips under load went from 1.3 s to 0.5 s.
3. **Simulator: channel bulk delay.** The line model's interpolator needs 17
   samples of lookahead; too small a delay silently fed zeros and looked like
   a broken receiver. It now warns.
4. **Not a problem: echo tail length.** The transformer and codec filters
   lengthen the echo path, but 64 canceller taps already reach full speed in
   this model; 128 or 256 taps changed nothing.

## What the smoke test cannot show

- Whether the real Dreamcast agrees with the SPEC-CHECK details of the V.32bis
  handshake (docs/spec-verify.md).
- Real analog behaviour: transformer saturation, ground loops, the actual hybrid
  balance, codec levels.
- CPU time on the RP2350 (measure with the load pin, GP24).
- V.42: the fake Dreamcast does not try it; the real one will (docs/dreamcast-notes.md).
