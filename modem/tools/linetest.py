#!/usr/bin/env python3
"""Line test: a real USB modem calls the soft modem, speed by speed, slowest first.

Both plug into the same computer:
  --dut  the soft modem (RP2350 USB modem build), which also feeds the line
  --ref  an ordinary USB modem (the kind DreamPi uses), the calling side, in place of the
         Dreamcast: its phone socket goes to the soft modem's line socket

For each step both modems are pinned to one modulation and rate with AT+MS. Then:
  1. The soft modem plays a dial tone (voice mode, as dreampi.py does) and the reference
     modem dials "1" (blind, ATX3, unless --dialtone).
  2. The soft modem hears the digit and answers (ATA).
  3. Both say CONNECT: rates are noted.
  4. Data both ways at once for --seconds: numbered frames with a CRC, counted good,
     damaged and missing.
  5. Round-trip time of small frames (ping-pong through both modems).
  6. Hang up; the soft modem's ATI1/ATI2 (echo delay, training MSE, events) go in the log.

Stops at the first step that fails, unless --keep-going. Writes a CSV summary and a full log.

usage: linetest.py --dut /dev/ttyACM0 --ref /dev/ttyACM1 [--from "V.32bis 9600"] [--to ...]
                   [--seconds 15] [--keep-going] [--dialtone] [--only "V.34 28800"]
needs: pip install pyserial
"""
import argparse, os, random, statistics, struct, sys, threading, time, zlib
import serial

STEPS = [("V.22 1200", "V22,0,1200,1200"), ("V.22bis 2400", "V22B,0,2400,2400")]
STEPS += [(f"V.32bis {r}", f"V32B,0,{r},{r}") for r in (4800, 7200, 9600, 12000, 14400)]
STEPS += [(f"V.34 {r}", f"V34,0,{r},{r}") for r in range(2400, 33601, 2400)]

LOG = None

def log(msg):
    line = f"{time.strftime('%H:%M:%S')} {msg}"
    print(line)
    if LOG:
        LOG.write(line + "\n"); LOG.flush()


class Modem:
    def __init__(self, name, port):
        self.name = name
        self.s = serial.Serial(port, 115200, timeout=0.05, write_timeout=5)
        self.buf = b""
        self.lock = threading.Lock()

    def write(self, b):
        self.s.write(b)

    def read_some(self):
        d = self.s.read(4096)
        self.buf += d
        return d

    def wait(self, wants, timeout):
        """read until one of `wants` (bytes) appears; returns (which, text) or (None, text)"""
        end = time.time() + timeout
        while time.time() < end:
            for w in wants:
                i = self.buf.find(w)
                if i >= 0:
                    j = self.buf.find(b"\n", i)
                    if j < 0 and w in (b"CONNECT",):
                        break            # wait for the whole CONNECT line
                    j = len(self.buf) if j < 0 else j + 1
                    text, self.buf = self.buf[:j], self.buf[j:]
                    return w, text
            self.read_some()
        text, self.buf = self.buf, b""
        return None, text

    def cmd(self, c, timeout=5, wants=(b"OK", b"ERROR")):
        self.buf = b""
        self.s.reset_input_buffer()
        self.write(c.encode() + b"\r")
        w, text = self.wait(wants, timeout)
        log(f"  {self.name} > {c}  ->  {text.decode(errors='replace').strip()!r}")
        return w

    def escape_hangup(self):
        time.sleep(1.3); self.write(b"+++"); time.sleep(1.3)
        self.cmd("ATH0", 5, (b"OK", b"ERROR", b"NO CARRIER"))


def dial_tone_writer(m, stop):
    import math
    tone = bytes(max(1, min(255, 128 + int(40 * math.sin(2 * math.pi * 350 * i / 8000)
                                         + 40 * math.sin(2 * math.pi * 440 * i / 8000)))) for i in range(800))
    tone = tone.replace(b"\x10", b"\x11")
    t0, sent = time.time(), 0
    while not stop.is_set():
        due = int((time.time() - t0) * 8000) + 1600
        while sent < due and not stop.is_set():
            m.write(tone); sent += len(tone)
        time.sleep(0.02)


# ---- data test: frames 0x7E len seq payload crc32, both directions at once ----

def make_frame(seq, rnd, big):
    n = rnd.randrange(16, 200 if big else 60)
    payload = bytes(rnd.getrandbits(8) for _ in range(n))
    body = struct.pack("<I", seq) + payload
    return b"\x7e" + bytes([len(body) + 4]) + body + struct.pack("<I", zlib.crc32(body))


class Rx:
    def __init__(self):
        self.buf = b""; self.good = 0; self.bad = 0; self.last = -1; self.missing = 0; self.bytes = 0

    def feed(self, d):
        self.buf += d
        while True:
            i = self.buf.find(b"\x7e")
            if i < 0: self.buf = b""; return
            if len(self.buf) < i + 2: self.buf = self.buf[i:]; return
            n = self.buf[i + 1]
            if len(self.buf) < i + 2 + n: self.buf = self.buf[i:]; return
            body, crc = self.buf[i + 2:i + 2 + n - 4], self.buf[i + 2 + n - 4:i + 2 + n]
            if n >= 8 and struct.pack("<I", zlib.crc32(body)) == crc:
                seq = struct.unpack("<I", body[:4])[0]
                if seq > self.last + 1: self.missing += seq - self.last - 1
                self.last = max(self.last, seq)
                self.good += 1; self.bytes += n + 2          # whole frame: what the line carried
                self.buf = self.buf[i + 2 + n:]
            else:
                self.bad += 1
                self.buf = self.buf[i + 1:]


def data_test(a, b, seconds, rate):
    """a -> b and b -> a at the same time; returns stats per direction. Each side sends a little
    faster than the line can carry (8N1: rate / 10 bytes/s), never more than 0.3 s ahead."""
    stop = threading.Event()
    res = {}

    def sender(m, seed):
        rnd = random.Random(seed); seq = 0; sent = 0; t0 = time.time()
        while not stop.is_set():
            if sent > (time.time() - t0) * rate / 10 * 1.05 + rate / 10 * 0.3:
                time.sleep(0.01); continue
            f = make_frame(seq, rnd, rate >= 9600)
            try:
                m.write(f)
            except serial.SerialTimeoutException:
                continue
            seq += 1; sent += len(f)
        res[m.name + "_sent"] = seq

    def receiver(m, key):
        rx = Rx()
        while not stop.is_set():
            d = m.s.read(4096)
            if d: rx.feed(d)
            if b"NO CARRIER" in d: res[key + "_dropped"] = True
        res[key] = rx

    ts = [threading.Thread(target=sender, args=(a, 1)), threading.Thread(target=sender, args=(b, 2)),
          threading.Thread(target=receiver, args=(b, "a_to_b")), threading.Thread(target=receiver, args=(a, "b_to_a"))]
    t0 = time.time()
    for t in ts: t.start()
    time.sleep(seconds)
    stop.set()
    for t in ts: t.join(10)
    res["secs"] = time.time() - t0
    return res


def ping(a, b, count=20):
    rtts = []
    for k in range(count):
        a.s.reset_input_buffer(); b.s.reset_input_buffer()
        tag = b"\x7e" + bytes([k]) * 16
        t0 = time.time()
        a.write(tag)
        got, end = b"", time.time() + 3
        while tag not in got and time.time() < end:
            got += b.s.read(64)
        if tag not in got: continue
        b.write(tag)
        got, end = b"", time.time() + 3
        while tag not in got and time.time() < end:
            got += a.s.read(64)
        if tag in got: rtts.append((time.time() - t0) * 1000)
    return rtts


def run_step(dut, ref, name, ms, args):
    log(f"== {name}")
    r = {"step": name}
    # reset and pin both modems
    dut.cmd("ATZ0"); time.sleep(0.5); dut.cmd("ATE0W2")
    if dut.cmd(f"AT+MS={ms}") != b"OK":
        r["result"] = "soft modem refused AT+MS"; return r
    ref.cmd("ATZ"); time.sleep(0.5); ref.cmd("AT&F"); ref.cmd("ATE0V1Q0W2")
    ref.cmd("ATX4" if args.dialtone else "ATX3")
    ref.cmd("AT\\N0"); ref.cmd("AT%C0"); ref.cmd("ATS7=60")
    if ref.cmd(f"AT+MS={ms}") != b"OK":
        r["result"] = "reference modem refused AT+MS (not supported there)"; return r
    time.sleep(1.0)                                     # the soft modem takes the setting on-hook

    # dial tone, the reference dials, the soft modem hears the digit
    for c in ("AT+FCLASS=8", "AT+VLS=1", "AT+VSM=1,8000"): dut.cmd(c)
    if dut.cmd("AT+VTX", 5, (b"CONNECT", b"ERROR")) != b"CONNECT":
        r["result"] = "soft modem: no voice mode"; return r
    stop = threading.Event()
    tw = threading.Thread(target=dial_tone_writer, args=(dut, stop)); tw.start()
    ref.buf = b""; ref.write(b"ATDT1\r")
    t0, digit = time.time(), None
    while time.time() - t0 < 20 and not digit:
        d = dut.s.read(256)
        i = d.find(b"\x10")
        if i >= 0 and i + 1 < len(d) and chr(d[i + 1]) in "0123456789*#": digit = chr(d[i + 1])
    stop.set(); tw.join()
    if not digit:
        dut.write(b"\x10\x03"); dut.cmd("ATH0"); ref.cmd("ATH0")
        r["result"] = "soft modem heard no digit (is the line fed? does the reference modem go off-hook?)"; return r
    log(f"  soft modem heard digit {digit}")
    dut.write(b"\x10\x03"); time.sleep(0.3); dut.cmd("ATH0")
    dut.buf = b""; dut.write(b"ATA\r")
    t_ans = time.time()
    w1, txt1 = dut.wait((b"CONNECT", b"NO CARRIER", b"ERROR"), 70)
    w2, txt2 = ref.wait((b"CONNECT", b"NO CARRIER", b"BUSY", b"NO DIAL"), 10)
    log(f"  soft modem: {txt1.decode(errors='replace').strip()!r}  reference: {txt2.decode(errors='replace').strip()!r}")
    r["train_s"] = round(time.time() - t_ans, 1)
    def rate(t):
        try: return int(t.split(b"CONNECT", 1)[1].split()[0].split(b"/")[0])
        except Exception: return 0
    r["dut_rate"], r["ref_rate"] = rate(txt1), rate(txt2)
    if w1 != b"CONNECT" or w2 != b"CONNECT":
        r["result"] = "no connection"
        dut.cmd("ATH0"); ref.cmd("ATH0")
        dut.cmd("ATI1"); dut.cmd("ATI2")
        return r

    # data both ways, then ping-pong
    res = data_test(ref, dut, args.seconds, min(r["dut_rate"], r["ref_rate"]) or 1200)
    for key, label in (("a_to_b", "up"), ("b_to_a", "down")):        # up = reference (Dreamcast side) -> soft modem
        rx = res.get(key)
        if rx:
            r[f"{label}_bps"] = int(rx.bytes * 8 / res["secs"])
            r[f"{label}_good"], r[f"{label}_bad"], r[f"{label}_missing"] = rx.good, rx.bad, rx.missing
    r["dropped"] = bool(res.get("a_to_b_dropped") or res.get("b_to_a_dropped"))
    time.sleep(2.0)                                     # let the queues drain
    ref.s.reset_input_buffer(); dut.s.reset_input_buffer()
    rtts = ping(ref, dut)
    r["rtt_ms"] = round(statistics.median(rtts)) if rtts else None
    ref.escape_hangup(); dut.escape_hangup()
    dut.cmd("ATI1"); dut.cmd("ATI2")
    bad = r.get("up_bad", 1) + r.get("down_bad", 1) + r.get("up_missing", 0) + r.get("down_missing", 0)
    good = r.get("up_good", 0) + r.get("down_good", 0)
    rate = min(r["dut_rate"], r["ref_rate"]) or 1
    eff = min(r.get("up_bps", 0), r.get("down_bps", 0)) / rate      # 8N1 frames carry at most ~0.8 of the bit rate
    r["efficiency"] = round(eff, 2)
    ok = not r["dropped"] and good >= 4 and eff >= 0.6 and bad <= max(1, good // 1000)
    # the step pins the reference modem to one rate: a connection at another rate is a fallback
    want = int(name.split()[-1])
    # (a modem that reports its serial speed, e.g. CONNECT 115200, is not judged by it)
    if any(x and x <= 33600 and x != want for x in (r["ref_rate"], r["dut_rate"])):
        r["fallback"] = True
        ok = False
    r["result"] = "PASS" if ok else ("FALLBACK" if r.get("fallback") else "FAIL")
    log(f"  {r}")
    return r


def main():
    global LOG
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dut", required=True); ap.add_argument("--ref", required=True)
    ap.add_argument("--from", dest="frm"); ap.add_argument("--to"); ap.add_argument("--only", action="append")
    ap.add_argument("--seconds", type=float, default=15)
    ap.add_argument("--keep-going", action="store_true"); ap.add_argument("--dialtone", action="store_true")
    ap.add_argument("--out", default="linetest")
    args = ap.parse_args()
    names = [s for s, _ in STEPS]
    steps = STEPS
    if args.only: steps = [s for s in STEPS if s[0] in args.only]
    else:
        a = names.index(args.frm) if args.frm else 0
        b = names.index(args.to) + 1 if args.to else len(STEPS)
        steps = STEPS[a:b]
    LOG = open(args.out + ".log", "a")
    dut, ref = Modem("soft", args.dut), Modem("ref ", args.ref)
    for m in (dut, ref):
        if m.cmd("AT") != b"OK": sys.exit(f"{m.name}: no OK to AT on its port")
    dut.cmd("ATI"); ref.cmd("ATI3"); ref.cmd("AT+GMM")
    results = []
    for name, ms in steps:
        r = run_step(dut, ref, name, ms, args)
        results.append(r)
        if r["result"] != "PASS" and not args.keep_going and "refused" not in r["result"]:
            break
    cols = ["step", "result", "dut_rate", "ref_rate", "train_s", "up_bps", "down_bps", "efficiency", "up_bad", "up_missing",
            "down_bad", "down_missing", "rtt_ms", "dropped"]
    with open(args.out + ".csv", "w") as f:
        f.write(",".join(cols) + "\n")
        for r in results: f.write(",".join(str(r.get(c, "")) for c in cols) + "\n")
    print("\n%-14s %-6s %7s %7s %8s %8s %7s" % ("step", "result", "rate", "train", "up b/s", "down b/s", "rtt"))
    for r in results:
        print("%-14s %-6s %7s %6ss %8s %8s %5sms  %s" % (r["step"], r["result"][:6], r.get("dut_rate", ""),
              r.get("train_s", ""), r.get("up_bps", ""), r.get("down_bps", ""), r.get("rtt_ms", ""),
              "" if r["result"] in ("PASS", "FAIL") else r["result"]))
    log(f"summary in {args.out}.csv, details in {args.out}.log")


if __name__ == "__main__":
    main()
