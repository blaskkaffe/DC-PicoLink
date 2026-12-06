# Bring-up and test loop

Go in this order. Each step checks one thing, so a failure points at one
part of the build.

## 1. Host tests (no hardware)

```
make test
```

Runs the V.22bis and V.32bis matrices, rate-fallback checks, stress runs,
5-minute calls, V.8 negotiation, end-to-end calls (DTMF, pulse and blind
dialling; V.32bis, V.22bis-only and V.8 callers) and the link framing test.
Everything must say PASS. It takes about a minute.

## 2. Flash the RP2350 alone

```
cd firmware/rp2350 && mkdir -p build && cd build
PICO_SDK_PATH=/path/to/pico-sdk cmake .. && make -j
```

Hold BOOT, plug in the RP2350-Zero, copy `dcmodem_fw.uf2`. Before it is
stacked, put a 3.3 V USB-serial adapter on GP0 (adapter TX) and GP1 (adapter RX)
and run:

```
python3 tools/capture.py /dev/ttyUSB0 --seconds 10 --out boot
```

You should see the HELLO line, then `STATE 1 codec ok`. If it says
`CODEC NOT RESPONDING`, check I2C wiring, CSB/MODE and that MCLK is
reaching the codec (12 MHz on GP21). The RGB LED is red without a codec and
dim blue when the codec answers and the line is on-hook.

## 3. Test with an ordinary telephone first

Plug any analog phone into the RJ11 in place of the Dreamcast. It is easier
to debug than a modem because you can hear it.

- Lift the handset: the LED turns on and you hear a 425 Hz dial tone.
- Dial a number (tone or pulse): the dial tone stops; capture.py prints each
  DIGIT and then DIALED.
- After 2 s you hear one ringback burst, then the 2100 Hz answer tone, then
  about 3 s of the V.32bis AC signal (a two-tone buzz), then the V.22bis
  hiss when nobody answers it.
- Hang up: ONHOOK.

No dial tone usually means no loop current (check the 24 V feed and the
LM317) or no hook detection (check the opto, and GP22 going low).

## 4. The Dreamcast

Use any dial-up game or the web browser with any phone number. The expected
sequence is DIALED → ANSWER_TONE → TRAINING → CONNECT 14400 V.32bis. Record
the call:

```
python3 tools/capture.py /dev/ttyUSB0 --seconds 40 --out dc1
```

Send all four files (`dc1_rx.wav`, `dc1_tx.wav`, `dc1_clean.wav`,
`dc1_events.txt`) back. `sim/replay` runs the exact firmware receiver on the
recording:

```
make
./build/replay dc1_clean.wav --clean      # V.32bis: what the receiver saw after echo cancelling
./build/replay dc1_rx.wav                 # V.22bis, or the dialling part of any call
```

It shows where the handshake goes wrong and what the receiver decoded.
For V.32bis, the line state in the events file says which part of the
handshake the Dreamcast reached; docs/spec-verify.md lists what to check for
each part.

Try once with V.8 on (`LINK_KEY_V8_ENABLE`, or `CONFIG_DCM_V8_ENABLE` on the
ESP32-S3) and once with it off. Both should connect; a capture of the V.8
call is the first piece of evidence for Milestone 3.

## 5. With the ESP32-S3

Set Wi-Fi and the DNS server in `idf.py menuconfig` → dcmodem, build and
flash:

```
cd firmware/esp32s3
idf.py set-target esp32s3 && idf.py menuconfig && idf.py build flash monitor
```

Stack the boards with GP0↔GPIO43 and GP1↔GPIO44 joined (docs/hardware.md §0);
the ESP32's log is on its USB socket. It should show the modem HELLO. A Dreamcast call should then go
OFFHOOK → dialled → CONNECT 2400 → "PPP up: Dreamcast is 192.168.167.2".
