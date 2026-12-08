# Line test: a real USB modem calls the soft modem

The quickest way to test the soft modem on hardware, speed by speed. Both modems go on one
computer:

- **The soft modem** (the RP2350 USB modem build, docs/usb-modem.md) feeds the line.
- **An ordinary USB voice modem** (the kind DreamPi uses) calls it, in place of the Dreamcast.

```
computer ──USB── soft modem (RP2350 + line parts) ──RJ11── phone cord ──RJ11── USB modem ──USB── computer
```

A real modem is a complete, independent V.22/V.32bis/V.34 implementation. A test that passes
against it is worth more than any simulation. It is also faster than using the Dreamcast:
- each step is scripted;
- data errors are counted exactly;
- both modems' views are in one log.

## Run it

```
pip install pyserial
python3 tools/linetest.py --dut /dev/ttyACM0 --ref /dev/ttyACM1
```

On Linux, `ls /dev/serial/by-id/` tells the ports apart: the soft modem is `DC-PicoLink_...`.

**What it runs:** steps from the slowest up, stopping at the first failure:
- V.22 1200, V.22bis 2400;
- V.32bis 4800, 7200, 9600, 12000, 14400;
- V.34 2400 … 33600 in steps of 2400.

**Each step:**
1. Both modems are pinned to the step's rate (`AT+MS`).
2. The soft modem plays a dial tone (voice mode, as DreamPi does), and the USB modem dials `1`.
3. The soft modem answers when it hears the digit.
4. Data runs both ways for 15 s: numbered frames with CRC, counted good, damaged and missing.
5. Ping-pong round-trip time.
6. The soft modem's `ATI1`/`ATI2` (echo delay, training quality, events) go in the log.

| Option | |
| --- | --- |
| `--from "V.32bis 9600"`, `--to "V.34 9600"` | Run part of the list |
| `--only "V.34 14400"` | One step (repeat the option for more) |
| `--seconds 30` | Longer data test |
| `--keep-going` | Don't stop at a failure |
| `--dialtone` | The USB modem waits for our dial tone (ATX4) instead of dialling blind |
| `--out name` | Writes `name.csv` (summary) and `name.log` (everything both modems said) |

A step passes when all of these hold:
- both modems connect, at the step's rate;
- the line doesn't drop;
- throughput is at least 60 % of the rate (8N1 carries at most 80 %);
- no more than one frame in a thousand is damaged.

The modems run without error correction (`\N0`, `%C0`), so the test shows the raw modem.
Steps the USB modem refuses (`AT+MS` not supported there) are skipped.

**Send back:** `linetest.csv` and `linetest.log`.

## Without hardware: the virtual bench

`build/virtual_bench` simulates the whole bench in real time and shows up as two serial ports:
- the soft modem's AT layer, line control and PWM/ADC front end;
- a small Hayes modem around the simulator's caller modem.

They're connected through the line model of the minimal circuit. To run it:

```
make linetest-sim            # or: sim/linetest_sim.sh --only "V.32bis 14400"
```

It checks `linetest.py` itself and the AT layer through real serial ports. All steps from V.22
1200 to V.32bis 14400 pass on it, and V.34 from 2400 to 16800. At V.34 19200 and above the soft
modem measures the simulated no-hybrid line as too poor for the rate and ends the call ("no data
rate both ends allow"). A real line with a better echo path may go higher; 33600 also needs
symbol rates above 2400 baud, which are not in yet.

A step whose modems connect at another rate than the one it pins is reported as FALLBACK, not
PASS. (A modem that reports its serial speed, like CONNECT 115200, is not judged by it.)
