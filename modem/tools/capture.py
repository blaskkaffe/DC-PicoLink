#!/usr/bin/env python3
"""
Record line audio from the RP2350 modem for offline analysis.

Connect a 3.3 V USB-serial adapter to the RP2350-Zero's link pins (adapter RX <- GP1,
adapter TX -> GP0, GND), with the Zero not stacked on the ESP32-S3, then:

    pip install pyserial
    python3 tools/capture.py /dev/ttyUSB0 --seconds 40 --out call1

Writes call1_rx.wav (what the Dreamcast sent us), call1_tx.wav (what we sent),
call1_clean.wav (our input after the echo canceller, what the V.32bis
receiver actually saw) and call1_events.txt. Make a call from the Dreamcast while it records.
Send the files back for analysis with sim/replay.
"""
import argparse, struct, sys, time, wave

FLAG, ESC = 0x7E, 0x7D
T_DATA, T_EVENT, T_LOG, T_STATUS, T_HELLO, T_CREDIT, T_TAP = 0x01, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15
T_SET = 0x21
KEY_TAP = 7
EVENTS = ["OFFHOOK", "ONHOOK", "DIGIT", "DIALED", "ANSWERING", "CONNECT", "NO_CARRIER", "STATE"]


def crc16(data, crc=0xFFFF):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else (crc << 1)
            crc &= 0xFFFF
    return crc


def encode(t, payload=b""):
    body = bytes([t]) + payload
    c = crc16(body)
    body += bytes([c & 0xFF, c >> 8])
    out = bytearray([FLAG])
    for b in body:
        if b in (FLAG, ESC):
            out += bytes([ESC, b ^ 0x20])
        else:
            out.append(b)
    out.append(FLAG)
    return bytes(out)


class Decoder:
    def __init__(self):
        self.buf, self.esc, self.inframe = bytearray(), False, False

    def feed(self, data):
        for b in data:
            if b == FLAG:
                if self.inframe and len(self.buf) >= 3:
                    body, got = bytes(self.buf[:-2]), self.buf[-2] | (self.buf[-1] << 8)
                    if crc16(body) == got:
                        yield body[0], body[1:]
                self.buf, self.esc, self.inframe = bytearray(), False, True
                continue
            if not self.inframe:
                continue
            if b == ESC:
                self.esc = True
                continue
            if self.esc:
                b ^= 0x20
                self.esc = False
            self.buf.append(b)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("--baud", type=int, default=921600)
    ap.add_argument("--seconds", type=float, default=40)
    ap.add_argument("--out", default="capture")
    a = ap.parse_args()

    import serial
    s = serial.Serial(a.port, a.baud, timeout=0.05)
    s.write(encode(T_SET, struct.pack("<Bi", KEY_TAP, 1)))
    rx_pcm, tx_pcm, clean_pcm = bytearray(), bytearray(), bytearray()
    log = open(a.out + "_events.txt", "w")
    dec = Decoder()
    t0 = time.time()
    print("recording... make a call from the Dreamcast now (Ctrl-C to stop early)")
    try:
        while time.time() - t0 < a.seconds:
            for t, p in dec.feed(s.read(4096)):
                ts = len(rx_pcm) / 2 / 8000.0
                if t == T_TAP and len(p) == 240:
                    rx_pcm += p[:80]
                    tx_pcm += p[80:160]
                    clean_pcm += p[160:]
                elif t == T_EVENT and len(p) >= 5:
                    ev, arg = p[0], struct.unpack("<i", p[1:5])[0]
                    name = EVENTS[ev] if ev < len(EVENTS) else str(ev)
                    line = f"{ts:8.3f}  {name} {arg} {p[5:].decode(errors='replace')}"
                    print(line)
                    log.write(line + "\n")
                elif t in (T_HELLO, T_LOG):
                    print("modem:", p.decode(errors="replace"))
    except KeyboardInterrupt:
        pass
    s.write(encode(T_SET, struct.pack("<Bi", KEY_TAP, 0)))
    for name, pcm in (("_rx.wav", rx_pcm), ("_tx.wav", tx_pcm), ("_clean.wav", clean_pcm)):
        with wave.open(a.out + name, "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(8000)
            w.writeframes(bytes(pcm))
    print(f"wrote {a.out}_rx.wav, _tx.wav, _clean.wav ({len(rx_pcm) / 16000:.1f} s) and {a.out}_events.txt")


if __name__ == "__main__":
    main()
