#!/usr/bin/env python3
"""Bring-up helper for the USB modem build (docs/usb-modem.md, step 3).

Does what dreampi.py does up to the answer: voice mode, a 350 + 440 Hz dial tone, and prints
each digit the phone or Dreamcast dials. With --answer it then answers (ATA) 8 s after the
last digit, like DreamPi, and prints what the modem says. Ctrl-C to stop; ATI1/ATI2 are
printed at the end.

usage: usbmodem_test.py /dev/ttyACM0 [--answer]
needs: pip install pyserial
"""
import math, sys, time
import serial

def cmd(s, c, want=b"OK", t=3.0):
    s.write(c.encode() + b"\r\n")
    end, buf = time.time() + t, b""
    while time.time() < end:
        buf += s.read(256)
        if want in buf or b"ERROR" in buf:
            break
    print(f"> {c}\n{buf.decode(errors='replace').strip()}")
    return buf

def main():
    if len(sys.argv) < 2:
        print(__doc__); sys.exit(1)
    s = serial.Serial(sys.argv[1], 115200, timeout=0.02)
    answer = "--answer" in sys.argv
    cmd(s, "ATZ0"); time.sleep(1)
    cmd(s, "AT&F0"); cmd(s, "ATE0W2")
    cmd(s, "AT+FCLASS=8"); cmd(s, "AT+VLS=1"); cmd(s, "AT+VSM=1,8000")
    cmd(s, "AT+VTX", b"CONNECT")
    tone = bytes(
        min(255, max(0, 128 + int(40 * math.sin(2 * math.pi * 350 * i / 8000) + 40 * math.sin(2 * math.pi * 440 * i / 8000)))) or 1
        for i in range(800))
    tone = tone.replace(b"\x10", b"\x11")
    print("dial tone on; lift the phone / start the Dreamcast's dial-up")
    digits, last, t0, sent = "", None, time.time(), 0
    try:
        while True:
            # keep the tone flowing at 8000 samples/s
            due = int((time.time() - t0) * 8000) + 1600
            while sent < due:
                s.write(tone); sent += len(tone)
            data = s.read(256)
            i = 0
            while i < len(data) - 1:
                if data[i] == 0x10 and chr(data[i + 1]) in "0123456789*#ABCD":
                    digits += chr(data[i + 1]); last = time.time()
                    print(f"digit {chr(data[i + 1])}   number so far: {digits}")
                    i += 2
                else:
                    i += 1
            if answer and last and time.time() - last > 2.0:
                break
            time.sleep(0.01)
    except KeyboardInterrupt:
        pass
    s.write(b"\x00\x10\x03\r\n"); time.sleep(1); s.write(b"+++"); time.sleep(1)
    cmd(s, "ATH0"); cmd(s, "ATZ0"); time.sleep(1); cmd(s, "AT&F0"); cmd(s, "ATE0W2")
    if answer and last:
        time.sleep(max(0, 8 - (time.time() - last)))
        buf = cmd(s, "ATA", b"CONNECT", 60)
        if b"CONNECT" in buf:
            print("connected; showing the first bytes from the Dreamcast (PPP), Ctrl-C to hang up")
            try:
                end = time.time() + 10
                while time.time() < end:
                    d = s.read(256)
                    if d:
                        print(d.hex(" "))
            except KeyboardInterrupt:
                pass
            time.sleep(1); s.write(b"+++"); time.sleep(1.2)
            cmd(s, "ATH0")
    cmd(s, "ATI1"); cmd(s, "ATI2")

if __name__ == "__main__":
    main()
