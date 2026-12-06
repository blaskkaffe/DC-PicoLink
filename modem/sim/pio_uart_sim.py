#!/usr/bin/env python3
"""Cycle-level check of the link's PIO UART (firmware/rp2350/src/link_uart.pio).

Runs the real opcodes from the pioasm-generated header with the PIO's fractional
clock divider and 2-cycle input synchroniser:
  - RX against an ESP32-like UART at 921600 baud +-3 %, with random idle gaps,
    a framing error and garbage like the ESP32's ROM boot log at 115200;
  - TX decoded by an ideal receiver (bit timing within 2 % at the bit centres);
  - TX looped into RX.

usage: pio_uart_sim.py <build-dir>/link_uart.pio.h [sys_mhz]
"""
import random, re, sys

BAUD = 921600

def load(txt, name):
    body = txt.split(f"{name}_program_instructions[] = {{")[1].split("};")[0]
    prog = [int(m, 16) for m in re.findall(r"0x([0-9a-f]{4}),", body)]
    wt = int(re.search(rf"#define {name}_wrap_target (\d+)", txt).group(1))
    w = int(re.search(rf"#define {name}_wrap (\d+)", txt).group(1))
    return prog, wt, w

class SM:
    """One state machine, one pin (the UART line), shift right, no autopush/pull."""
    def __init__(s, prog, wt, w, ss, div, autopush=0):
        s.p, s.wt, s.w = prog, wt, w
        s.ssbits, s.ssopt = ss
        s.pc = 0; s.x = s.y = 0
        s.isr = s.isc = 0; s.osr = 0; s.osc = 32
        s.rx, s.tx = [], []
        s.delay = 0; s.pin = 1
        s.hist = [1, 1, 1]
        s.div_int = int(div); s.div_frac = int(round((div - int(div)) * 256)) & 255
        s.acc = 0; s.cnt = 0; s.autopush = autopush

    def tick(s, line):
        """one system clock; returns True if the SM executed this cycle"""
        s.hist.append(line); s.hist.pop(0)
        s.cnt += 1
        need = s.div_int + (1 if (s.acc + s.div_frac) >= 256 else 0)
        if s.cnt < need: return False
        s.cnt = 0; s.acc = (s.acc + s.div_frac) & 255
        s.step(s.hist[0])
        return True

    def step(s, inp):
        if s.delay: s.delay -= 1; return
        ins = s.p[s.pc]
        op, f = ins >> 13, (ins >> 8) & 31
        dbits = 5 - s.ssbits
        dly = f & ((1 << dbits) - 1)
        side = None
        if s.ssbits:
            sf = f >> dbits
            if s.ssopt:
                if sf >> (s.ssbits - 1): side = sf & ((1 << (s.ssbits - 1)) - 1)
            else: side = sf
        nxt = s.pc + 1
        if s.pc == s.w: nxt = s.wt
        stall = False
        a, b = (ins >> 5) & 7, ins & 31
        if op == 0:                                       # JMP
            take = {0: True, 1: s.x == 0, 2: s.x != 0, 3: s.y == 0, 4: s.y != 0,
                    5: s.x != s.y, 6: inp == 1, 7: s.osc < 32}[a]
            if a == 2: s.x = (s.x - 1) & 0xFFFFFFFF
            if a == 4: s.y = (s.y - 1) & 0xFFFFFFFF
            if take: nxt = b
        elif op == 1:                                     # WAIT
            pol, src = (ins >> 7) & 1, (ins >> 5) & 3
            assert src == 1 and b == 0, "only 'wait pin 0' is modelled"
            if inp != pol: stall = True
        elif op == 2:                                     # IN pins (shift right)
            assert a == 0
            n = b or 32
            v = inp & ((1 << n) - 1)
            if s.autopush and s.isc >= s.autopush:        # full from before: stall until room
                if len(s.rx) >= 8: return
                s.rx.append(s.isr); s.isr = s.isc = 0
            s.isr = ((s.isr >> n) | (v << (32 - n))) & 0xFFFFFFFF; s.isc = min(32, s.isc + n)
            if s.autopush and s.isc >= s.autopush and len(s.rx) < 8:
                s.rx.append(s.isr); s.isr = s.isc = 0
        elif op == 3:                                     # OUT pins (shift right)
            assert a == 0
            n = b or 32
            s.pin = s.osr & 1 if n == 1 else s.osr & 1
            s.osr >>= n; s.osc = min(32, s.osc + n)
        elif op == 4:
            if (ins >> 7) & 1:                            # PULL block
                if s.tx: s.osr = s.tx.pop(0); s.osc = 0
                elif (ins >> 5) & 1: stall = True
                else: s.osr = s.x; s.osc = 0
            else:                                         # PUSH
                if len(s.rx) < 8: s.rx.append(s.isr)
                s.isr = s.isc = 0
        elif op == 7:                                     # SET
            if a == 1: s.x = b
            elif a == 2: s.y = b
            elif a == 0: s.pin = b & 1
            else: raise ValueError("set dest")
        else:
            raise ValueError(f"op {op} not modelled")
        if side is not None: s.pin = side                  # side-set happens even when stalled
        if stall: return
        s.pc = nxt; s.delay = dly

def uart_wave(data, baud, sys_hz, gaps, frame_err=()):
    """line level per system clock for bytes 'data' at 'baud' (8N1)"""
    out = []; per = sys_hz / baud; t = 0.0
    def put(level, bits):
        nonlocal t
        t += bits * per
        while len(out) < int(t): out.append(level)
    put(1, 20)
    for i, byte in enumerate(data):
        put(0, 1)
        for k in range(8): put((byte >> k) & 1, 1)
        put(0 if i in frame_err else 1, 1)
        put(1, gaps[i] if i < len(gaps) else 0)
    put(1, 30)
    return out

def rx_collect(rx_prog, sys_hz, wave):
    sm = SM(*rx_prog, sys_hz / (8 * BAUD), autopush=8); got = []
    for lvl in wave:
        sm.tick(lvl)
        while sm.rx: got.append((sm.rx.pop(0) >> 24) & 0xFF)   # DMA drains at once
    return got

def tx_wave(tx_prog, sys_hz, data, n_cycles):
    sm = SM(*tx_prog, sys_hz / (8 * BAUD)); sm.pin = 1
    q = list(data); out = []
    for _ in range(n_cycles):
        while q and len(sm.tx) < 8: sm.tx.append(q.pop(0))
        sm.tick(1); out.append(sm.pin)
    return out

def ideal_rx(wave, sys_hz, baud=BAUD):
    """decode by edges: start-bit falling edge, sample at bit centres; also
    reports the worst edge position error against the nominal bit grid"""
    per = sys_hz / baud; i = 0; got = []; worst = 0.0
    while i < len(wave) - int(10 * per):
        if wave[i] == 1 or (i and wave[i - 1] == 0): i += 1; continue
        start = i; byte = 0
        for k in range(8):
            c = int(start + (k + 1.5) * per)
            byte |= wave[c] << k
        stop = wave[int(start + 9.5 * per)]
        for j in range(start + 1, int(start + 9.5 * per)):    # edges inside the frame
            if wave[j] != wave[j - 1]:
                pos = (j - start) / per
                worst = max(worst, abs(pos - round(pos)))
        if stop: got.append(byte)
        i = int(start + 9.6 * per)
    return got, worst

def main():
    txt = open(sys.argv[1]).read()
    mhz = float(sys.argv[2]) if len(sys.argv) > 2 else 150.0
    hz = mhz * 1e6
    tx = load(txt, "link_uart_tx"); rx = load(txt, "link_uart_rx")
    tx = (tx[0], tx[1], tx[2], (2, True))                  # .side_set 1 opt
    rx = (rx[0], rx[1], rx[2], (0, False))
    rnd = random.Random(1)
    fails = 0; checks = 0
    def check(name, ok):
        nonlocal fails, checks
        checks += 1
        if not ok: fails += 1
        print(("PASS " if ok else "FAIL ") + name)

    data = bytes(rnd.randrange(256) for _ in range(300)) + bytes([0x00, 0xFF, 0x7E, 0x7D, 0x55, 0xAA])
    for ppm in (0, 30000, -30000, 15000, -15000):
        gaps = [rnd.choice((0, 0, 0, 0.3, 1, 5)) for _ in data]
        wave = uart_wave(data, BAUD * (1 + ppm / 1e6), hz, gaps)
        got = rx_collect(rx, hz, wave)
        check(f"RX {len(data)} bytes, ESP32 at {ppm/1e4:+.1f} % baud, random gaps", got == list(data))

    # back to back bytes at -3 %: the RX program must be ready for the next start bit
    wave = uart_wave(data, BAUD * 0.97, hz, [0] * len(data))
    check("RX back to back at -3 % baud", rx_collect(rx, hz, wave) == list(data))

    # framing error on byte 3 (stop bit low, then idle): delivered (the link CRC
    # drops its frame), and everything after it still arrives
    d = bytes([1, 2, 3, 4, 5, 6, 7])
    wave = uart_wave(d, BAUD, hz, [2] * len(d), frame_err={3})
    got = rx_collect(rx, hz, wave)
    check("RX resyncs after a byte without a stop bit", got == [1, 2, 3, 4, 5, 6, 7])
    # a break (line low for 3 byte times) in the middle: the bytes after it arrive
    br = uart_wave(b"\x11\x22", BAUD, hz, [1, 1]) + [0] * int(hz / BAUD * 30) + uart_wave(b"\x33\x44", BAUD, hz, [1, 1])
    got = rx_collect(rx, hz, br)
    check("RX after a break: following bytes intact", got[:2] == [0x11, 0x22] and got[-2:] == [0x33, 0x44])

    # ROM boot log at 115200 on the ESP32's TX (GPIO43): garbage, then the link must work
    boot = uart_wave(b"ESP-ROM:esp32s3-20210327\r\n", 115200, hz, [0] * 30)
    good = uart_wave(data[:50], BAUD, hz, [1] * 50)
    got = rx_collect(rx, hz, boot + [1] * int(hz / BAUD * 20) + good)
    check("RX after 115200 boot-log garbage: link bytes intact", got[-50:] == list(data[:50]))

    # TX: ideal receiver, bit timing
    w = tx_wave(tx, hz, data[:100], int(hz / BAUD * 10 * 104))
    got, worst = ideal_rx(w, hz)
    check(f"TX 100 bytes decoded by an ideal receiver", got == list(data[:100]))
    check(f"TX bit edges within 2 % of the bit grid (worst {worst*100:.2f} %)", worst < 0.02)
    check("TX idles high", w[0] == 1 and w[-1] == 1)

    # loopback TX -> RX
    w = tx_wave(tx, hz, data, int(hz / BAUD * 10 * (len(data) + 5)))
    check("TX looped into RX", rx_collect(rx, hz, w) == list(data))

    print(f"{checks - fails} / {checks} checks passed")
    sys.exit(1 if fails else 0)

if __name__ == "__main__":
    main()
