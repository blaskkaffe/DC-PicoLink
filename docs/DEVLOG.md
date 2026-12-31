# Development log

The working notes kept while the firmware was brought up (Oct 2026), unchanged apart from
this header. Build names (net5, net7, net8c…) refer to test builds before the repository
existed; file paths refer to the old layout (`source/` = today's `firmware/` + `host/`).

---

# RP2040 Dreamcast cable — handover summary

Attach the whole handover zip (this file, `source/`, `firmware/`, the Pi setup script) to a new chat.
README.md describes the design and WIRING.md the wiring. This file is the state of
the work.

## Current state (23 Oct 2026)

| Part | State |
|------|-------|
| Serial coder's cable (dcload, KOS console, DreamPi/Netlink PPP, AFO) | works (last regression-checked before the W5500 work; recheck pending) |
| W5500 emulation (KOS `w5500_adapter.c` → USB CDC-NCM `dcusb0`) | **works**: JaderFox tester, ping, RuneScape connects and logs in (net6, 250 MHz, 0 late / 0 underruns / 0 bad RECV) |
| SD card emulation (dcsd image on the Pi) | never tested on hardware since the MISO timing change |
| Pi side (`dreampi/`, `dc-cable-pi-setup.sh`) | works; dcusb0 192.168.99.1/24, DHCP .10–.50, DNS 46.101.91.123 |

**Latest firmware: `net7`** (23 Oct, 10:07), with the "safe updates" from the code review:
* GPIO4 (MISO / UART TX to DC RXD): fast slew rate + 8 mA drive (was slow / 4 mA).
* W5500 header hot path: only the four candidate answers are computed between the
  address word and the block-select word. The diagnostics (SysTick timestamps,
  FIFO level, loop counters) and the frame-state stores now run after the answer.
* `uart_tx`: stop bit exactly 1 bit (was 9/8: `pull side 1 [6]` + the CTS wait).
* Dead code removed: the `DC_FLOW_CONTROL` option (always on; the nop-patch path was
  unused) and the `uart_pio->irq = fe_bit` write (no PIO program raises that IRQ).
* Files: `dc_cable_net7.uf2` (200 MHz), `dc_cable_net7_250mhz.uf2`,
  `dc_cable_net7_sense.uf2`, `dc_cable_net7_sense_250mhz.uf2` (GPIO7 3.3 V sense).
* Host tests pass: test_w5500, test_sd, test_w5500_recv, pio_sim (56 checks), kos_replay.

**Pi side, 24 Oct: `dcusb0-vpn` (new; install with `sudo bash dc-cable-pi-setup.sh`).**
DreamPi gives a modem Dreamcast its own Dreamcast Live VPN address (tun0 + 1), so
peers/servers reach it on every port. dcusb0 was only masqueraded behind tun0's own
address, where DreamPi's INPUT rules drop new connections: that is the likely reason
AFO, Worms World Party, Quake 3 and UT online don't work over the W5500 (the cable
itself showed no errors in those sessions). `dcusb0-vpn.service` maps tun0+1 1:1 to the
Dreamcast's dcusb0 address (DNAT/SNAT in own chains DCUSB0_PRE/POST, FORWARD accept,
TCP MSS clamp in mangle POSTROUTING because DreamPi RETURNs tun0 traffic at the top of
mangle FORWARD), follows VPN reconnects and new DHCP leases (each game has its own
MAC), and steps aside while ppp0 is up. Dry-run tested with mocked ip/iptables only;
not yet on the real Pi. Check: `journalctl -u dcusb0-vpn` shows
`Dreamcast 192.168.99.x on dcusb0 = VPN address …`; `sudo iptables -t nat -L DCUSB0_PRE -n`.
Firmware net8f (23:38): net8e + `RX resync N:` detail lines. First one seen (DreamKarts):
a 69-byte frame's length header 0x0045 read as 0x0044 (last bit of the byte): a real
1-bit misread on the wire, recovered by the resync. KOS samples RXD after its own
CLK-high write (scif_spi_rw_byte: write CLK high, then read SCSPTR2), so the margin
after our "MISO right after the rising edge" is thin; widening it is the next PIO item.

**net8e (23 Oct 23:03, current; not yet on hardware as a whole):** everything below
(net8c) plus three changes from tonight's tests:
* **GPIO4 back to the default pad (slow slew, 4 mA) and the stop bit back to 9/8 bit**,
  i.e. net7's two cable→DC changes undone. On net7, DreamShell 4 crashed at boot
  (EXC_DATA_ADDRESS_WRITE, a bad pointer: corrupted SD data) and RuneScape wedged
  (22k bad RECVs). The A/B build net7r (= net7 with both reverted, banner 22:34:02) ran
  RuneScape 8 min clean (1829 out / 1814 in, 0 bad RECV, 0 underruns). net7p (pad only)
  was not tested separately. DreamShell on net7r/net8e: still to test.
* **SD is for the loader (openMenu) only** (`sd_locked` in spi_slave.c): once a program
  opens the W5500 socket, SD detection is off until the next SPI session or power-off.
  The status line ends in `SD allowed (loader)` / `SD off (a game opened the W5500 socket)`.
  `dcsd-mode sd` still forces SD. (net7r's RuneScape run still had 5 false SD switches:
  this removes them for good.)
  2026-12: the lock now ends when the program closes its socket (not only at the next
  session), so the openMenu fork can pause its network around SD access; a game keeps
  its socket open, so the RuneScape case stays covered.
* **RX resync on a bad RECV** (`w5_command`, w5500_model.h): an RX_RD beyond the data, or
  one that doesn't land on a sane 2-byte length header, drops the buffered frames and
  restarts at rx_wr (always a frame boundary). net7 put the old read position back; if
  that was itself inside a frame, KOS re-read the same garbage length forever. Status
  line: `RX resyncs`. `test_w5500_recv.c` reproduces the endless loop on the net7 model.
* Banners: `dc_cable_net8e.uf2` 23:03:06 (200 MHz), `dc_cable_net8e_250mhz.uf2` 23:03:47,
  `dc_cable_net8e_250mhz_nodiag.uf2` 23:04:28.
* Open: AFO over Netlink PPP: the link comes up (≈40 good PPP frames from the DC, no
  wire errors), then the DC goes quiet and redials. Same on net7 and net7r, so not the
  cable's TX path; look at the DreamPi/Netlink log and the AFO server side. Quake 3:
  master server never answers (8 out / 7 in, then silence): network side. openMenu
  "can't find SD card": reads 2 blocks and stops; check the image isn't mounted on the
  Pi and what openMenu expects.

**net8 candidate (`net8c`, 23 Oct, built 21:51–21:52, not yet on hardware):** the cleanup
below, done ahead of the net7 results so it is ready. **Test net7 first.** net8c only
replaces net7 once net7 is confirmed; then net8c gets the same checks.
* With `DC_DIAG=1` (the default) the core1 hot path (`w5_header`, `w5_frames`) is the
  same machine code as net7, instruction for instruction; only variable addresses
  differ, plus the underrun counter increment (2 instructions shorter). The PIO machine
  code is byte-identical (only labels were removed).
* **Sense wire found automatically (no more `_sense` builds):** GPIO7 (pull-down) high
  for 100 ms → the DC's 3.3 V decides power on/off (700 ms online delay, 20 ms
  offline) until the RP2040 loses power. Never high (no wire) → TXD/RTS sensing as
  before. Wire loose (DC drives TXD/RTS high for 2 s while GPIO7 is low) → back to
  TXD/RTS, re-found when it's high again. Runs on core0 (`sense_model.h`,
  `power_sense_task`); core1 only reads `dc_sense` in `dc_alive()` and the two
  timeouts (not in the header path). Host test: `test/test_sense.c`. Kept in RAM on
  purpose: a flash note would need a ~50 ms core0 interrupt-off erase, and the cable
  is powered from the Pi anyway. `-DDC_POWER_PIN=-1` turns it off. To check on
  hardware: banner ends `power sense wire not seen (auto)`; with the wire, DC on →
  `power sense GPIO7: found ...`; DC off → mode offline within ~20 ms.
* `DC_DIAG=0` saves 44.6 KB RAM (bss 135 → 90.6 KB) and 5.4 KB code. Its hot path is
  shorter (no SysTick timestamps, FIFO level or frame-list stores), so it needs its own
  hardware run before shipping.
* **Baud matching = dcload's formula exactly** (`baud_model.h`): above 115200 the wire
  rate is `1562500 / ((uint8_t)(1562500/req - 1) + 1)`, like dcload's
  `SCBRR = 50000000/(32*bps) - 1` in the 8-bit register. Requests above 1562500 wrap
  to SCBRR 255 = 6103 baud on the DC (e.g. `-b 1600000`), so the cable follows that
  and logs a hint to use 1500000/1562500. net7 passed >1562500 through unchanged.
  Host test `test/test_baud.c` checks every request 115201..4000000 against dcload.
  To check on hardware: `-b 1500000` → log `wire 1562500`; `-b 1600000` → the hint line.
* **False W5500 → SD switches fixed** (found in the net7 RuneScape log, 23 Oct 19:34–19:42:
  `switches to SD` went 3 → 7, `to W5500` 0 → 4, one SD frame each, during traffic
  bursts). Each one put the SD shifter on MISO for the rest of a W5500 frame (a corrupted
  RX packet; TCP retransmitted it, a UDP game would lose it). No SD image access happened.
  Two causes, both fixed in `sd_detect` / `w5_book`:
  - Detection was re-armed at every frame end, but the SD shifter's RX FIFO is only
    cleared by the realign in `w5_book` (bus idle ≥ 10 µs). In back-to-back frames the
    detector parsed stale bytes of earlier frames. Now it is armed only by that realign
    (and only if CS is still high after it), so it always sees a frame from byte 0.
  - One leading 0xFF was enough; KOS `sd_wait_ready()` always clocks ≥ 2. Now ≥ 2, which
    also rules out W5500 frames at address 0xFFxx. `test/test_sd_detect.c`: the old rule
    takes 20 W5500 frame shapes for SD commands, the new one none; every KOS SD command
    (14 commands, 1–4 extra 0xFF) is still detected.
  To check: in a long RuneScape/Quake 3 session `switches to SD` must not grow after the
  game has started.
* Same log, net7 otherwise clean over 8 min of RuneScape: 1767 frames out / 1774 in,
  0 underruns, 0 bad RECV, 0 buffer-full; 1 late read (RX buffer, after a 13 µs busy
  spell). The 644 short frames all came at the SD loader → game hand-over.
  Quake 3 (6p mod) log: 12 late reads, all the first Sn_CR poll right after a CR write
  (`w5_command` runs then, the DC polls ~4 µs later; it reads ff and polls again: harmless).
  Possible later optimisation: run the command's heavy part outside that window.
  Quake 3 master list: no reply reached the cable (8 out, 7 in, then silence) → network
  side; check with tcpdump on dcusb0/tun0, or connect by IP ("More").
* Files and banners: `dc_cable_net8c.uf2` (200 MHz, `21:51:23`),
  `dc_cable_net8c_250mhz.uf2` (`21:52:06`), `dc_cable_net8c_250mhz_nodiag.uf2`
  (`21:52:49`). Each works with or without the sense wire.
* Host tests pass on net8c: test_w5500, test_sd, test_w5500_recv, test_sense, test_baud (`-lm`), test_sd_detect, pio_sim (56/56 on
  200 MHz/250 MHz/nodiag), kos_replay.
* Build here: Pico SDK 2.1.1 + Ubuntu `gcc-arm-none-eabi` 13.2. A rebuild of net7 from
  this source gave UF2s the same size as the shipped ones.

**Next:**
1. Test net7 on both clocks: RuneScape (long session), Quake 3 (W5500 patch and 6p
   mod: master server list?), the JaderFox tester. Check the banner: `firmware Oct 23 2026 10:07:48` (200 MHz),
   `10:07:51` (250 MHz), `10:09:33` / `10:10:18` (sense builds); and that late / underrun / bad RECV stay at 0.
2. Serial regression: dcload-serial / dc-tool-ser, and DreamPi Netlink PPP or AFO
   (the new stop-bit length and pad drive affect serial too).
3. SD emulation: `sudo dcsd-mode sd`, then a KOS `/sd` program or DreamShell.
4. If net7 passes: run the same checks on `net8c_250mhz`, then on `net8c_250mhz_nodiag`.
   With net8c, also check power on/off with and without the sense wire.
5. Then the open items below (250 MHz default, `DC_DIAG` default off).

## Cleanup plan

Done in net8c:
* Old detectors behind `DC_FAST_DETECT=0` removed (the option is gone from CMake).
* Unused stats removed: `cs_glitches`, `common_t`. `book_lost` moved into `spi_stats`
  and reported (a status line, only when non-zero: the counts are then too low).
* One build option `DC_DIAG` (dcmode.h, `cmake -DDC_DIAG=0`): the PPP frame checker,
  the logic capture (a `DC_DIAG=0` build answers `dcsd-capture` with "not in this
  build"), the per-frame list, the late-read detail. The counters stay in all builds.
* PIO: unused labels `byte`, `byte_pull`, `data_push` dropped; the comment re-wrapped.
* `dcmode.h`: the `core1_beat` / `rts_stamp` comments fixed.
* Status line: "(MISO byte went out as ff)" now follows "burst underruns", where it
  belongs (it was after "bad RECV pointers").
* `dcsd-capture` said "lasts 2.6 ms"; the ring is 1.3 ms. Fixed, and the setup script's
  payload regenerated (the only payload change).
* README: `DC_DIAG` documented.
* Mac/Windows Pi support and the WinUSB descriptor were already gone in net7.

Still open (needs the hardware results):
* Make 250 MHz the default if both clocks test clean, and ship one build.
* Flip `DC_DIAG` to default 0 once nodiag tests clean (one line in dcmode.h).
* Later, not cleanup: give `sd_spi.pio` the W5500 program's own end-of-frame
  detection (it is restarted by the CPU after every frame). Do this only after SD is tested.

## Code review findings (23 Oct): pinout, hardware SPI/UART, PIO

* **Pinout is right; keep it.** The built-in SPI0 slave on GPIO2–5 would receive on
  GPIO4 and send on GPIO3, the opposite of the adapter's wiring. Even with a swap,
  the PL022 slave can't be a W5500:
  * in mode 0 it needs CS released between bytes;
  * it changes MISO on the falling edge, which is the bug fixed by the MISO-after-rising-edge change;
  * it needs a clock ≥ 12× the SPI clock.

  No UART receives on GPIO3, and UART1 TX (GPIO4) can't use GPIO5 as CTS. The PIO
  relies on the pin order: CLK is just below MOSI for the one-snapshot read in the
  gap loop, and four consecutive pins make `la_capture` one instruction.
* **PIO memory:** pio0 holds 31/32 instructions (uart_tx 5, uart_rx 10, dc_tx_meter 7,
  sd_spi 9) and uses all 4 SMs. pio1 holds 32/32 (w5500_spi 31, la_capture 1), SM0 + SM1.
* `w5500_spi` is at its minimum: the gap loop (6 instructions) is the cost of watching
  SCLK and CS with only one `jmp pin`. The input-sync bypass (−2 cycles) isn't needed
  now that there are 0 late reads.

## Hardware

Wiring: see WIRING.md. GPIO2 CLK/DC CTS, GPIO3 CMD/DC TXD, GPIO4 DAT0/DC RXD,
GPIO5 DAT3/DC RTS, GPIO6 →1 kΩ→ GPIO2, GND. The GPIO7 →10 kΩ→ SD VDD sense wire
is optional and only read by sense builds. The USB side goes to a DreamPi at
192.168.86.17 (user `pi`) with the Dreamcast Live VPN (tun0).

## Firmware structure

Pico SDK 2.1.1, `copy_to_ram`. Build: `cmake -DPICO_BOARD=pico [-DDC_SYS_KHZ=250000]
[-DDC_DIAG=0] [-DDC_POWER_PIN=7]`. `source/` is a git repo: `net7 baseline`, then
`net8 candidate cleanup`, `handover update`, `auto-detect the sense wire`, `baud: match dcload's divider`, `sd detect: no false switches` (`git log -p`).
* **core0** (`main.c`): TinyUSB (CDC serial `/dev/dccable`, vendor link for
  dcsd, CDC-NCM `dcusb0`), the UART bridge with DMA, auto-baud, the PPP checker, the
  KOS console sniffer (UART RX keeps running in SPI mode at 111607), status reports,
  logic capture.
* **core1** (`spi_slave.c`): offline / serial / SPI watchers. SPI runs with interrupts
  off and bus priority. The `w5_frames()` frame engine handles whole frames back to
  back: `w5_header()` (asm answer path, `w5_cand[4]` for BSB 0–3, late detection =
  control word already in the RX FIFO), `fast_word()`, `w5_mark()` at the end marker;
  bookkeeping (`w5_book`) runs only when the bus is idle ≥ 10 µs or deep in a data burst.
* `w5500_model.h`: register model. `w5_command()` ends with `w5_refresh()`:
  RX_RSR/TX_FSR must follow RECV/SEND at once. An invalid RX_RD on RECV is reset (`n_recv_bad`).
* PIO: `w5500_spi.pio` (frame ends found by the program; MISO changes right after
  the rising edge; `pull noblock` so a late answer is `ff` and never stalls),
  `sd_spi.pio`, `uart.pio`.
* Tests in `test/`: `test_w5500.c`, `test_w5500_recv.c`, `test_sd.c`
  (`gcc -O1 -I. test/X.c`), `pio_sim.py` / `kos_replay.py <build>/w5500_spi.pio.h`.

## History: how W5500 got working (22–23 Oct)

1. **Frames merged:** the CPU missed short CS-high gaps. Fix: the PIO program ends
   frames itself (CS high at a byte boundary, spike filter) and pushes a marker word.
2. **Answers late:** the address (16 bits) and block select (21 bits) are pushed
   separately, the answers are precomputed, and the answer path is inline asm. Frame-end
   bookkeeping is deferred, and the DMA soft reset restores the 576 register bytes.
3. **Stalls lost clocks:** `pull noblock`, so a late answer goes out as `ff` and the
   shifter keeps step.
4. **The probe failed:** the DC read the previous MISO bit (KOS samples RXD late; 0x08
   read as 0x04, found with VERSIONR = 0x08/0x02 test builds). Fix: MISO changes right
   after the rising edge. The first MOSI bit of each byte comes from the same pin
   snapshot that saw SCLK high.
5. **Bad RX pointers (Quake 3):**
   - A late read shifted a whole burst. Fix: decide lateness just before the
     store (control word already pushed → skip byte 0), so a late read costs one byte.
   - The model kept an impossible RX_RD. Fix: reset it.
6. **Core1 a frame behind (Quake 3 6p mod, 0.2 µs CS gaps):** the main loop's
   ~190 cycles per word was too slow. Fix: the frame engine `w5_frames()` (net5).
7. **237 bad RECV pointers (RuneScape):** RX_RSR was stale after RECV because
   `w5_refresh()` was deferred. Fix: refresh inside `w5_command()` (net6, verified on
   hardware: 0 bad, RuneScape logs in).

Other notes:
* The KOS sources used are `kernel/arch/dreamcast/hardware/scif-spi.c` and
  `network/w5500_adapter.c`.
* `eth_init` probes at boot. A second probe means the first one failed.
* AFO over serial reaches the lobby, but its game-room UDP gets no reply. That's
  probably on the server or VPN side, not the cable.
* Always check the firmware banner time in a log: twice an older build was tested by mistake.

## Serial: the Dreamcast's RTS (10-12 Nov 2026)

Symptom: dctest serial failed at every rate (37 of 111) and replies reached the Dreamcast
late, while a build with the RTS wait replaced by a nop passed 111 of 111. Measured with
the cable's pad report: the RTS pad reads low while the Dreamcast boots, high at the menu,
in games and in dctest, and only toggles during dcload transfers; with the Dreamcast off
the cable reports nothing. The adapter is passive (micro-SD to SD, direct wires), so the
high level comes from the Dreamcast when nothing drives the pin (the SH4's RTS2 is also
the MD8 mode pin; current KallistiOS turns MCE off). Nothing was damaged and the wait in
uart.pio was there from the first import: what changed was the Dreamcast program.
dcload-serial 1.0.6 + dc-tool-ser 1.0.7 uploads clean at 1.5 Mbaud with the wait and
without it; 1.6 Mbaud stops after the first block on both (the SCIF divider wraps).
Fix: the wait is gone (a nop, same timing): the cable never waits for RTS, as DreamPi 2.1 does
(rtscts=False). A version that obeyed RTS only while it toggled was tried and removed: Quake 3
drives RTS but pauses it, which flipped flow control on and off, and DreamPi does not use it.


## Zero stack: Dreamcast pins moved, ESP32 link over SPI (16 Nov 2026, not on hardware yet)

`-DDC_BOARD=zero-stack`: the Dreamcast on GPIO9-14 and the ESP32 link on SPI0 (GPIO2-7). The
W5500/SD PIO programs keep their absolute `wait gpio` (the tightest loops can't afford
anything else) and are loaded with those indexes moved (dc_pio_reloc.h). pio_sim and
kos_replay run the moved program with the pins at GPIO9: same 56 checks, same output. The
hand-written CS test in `w5_header` takes its shift from PIN_CTS (#26 on the pico layout as
before, #19 on the stack); the pico build's `w5_header` disassembly is identical to before.

Why SPI: the UART link carries ~300 KB/s each way; the Dreamcast's W5500 path needs ~1000 KB/s
out and ~550 KB/s in. The SPI link keeps the packets and chops the byte stream into 1024-byte
full-duplex chunks padded with 0x00 (an empty packet to the receiver). The ESP32 can only take
part in a transaction it has loaded, so it signals HS (post_setup high, post_trans low) and DR.

The timing simulation (tests/test_link_spi.c: both sides' real code, ESP-IDF's slave queue
modelled, random latencies, stalls, resets) found one real bug before any hardware: the
"probe" for an ESP32 stuck with HS high fired whenever the link was down, including right after
a reboot before the first packet, and then clocked into the chunk the ESP32 had just finished
(its post_trans hadn't run yet). Fix: probe only after a full second without a falling edge
since our last transaction ended. Throughput in the simulation at 15.6 MHz: ~1.4-1.6 MB/s each
way with both directions saturated; at 20.8 MHz ~1.7-2.0 MB/s.

HS/DR first sat on ESP32 GPIO43/44 (over the Zero's GP0/1). Moved to GPIO1/2 (over GP2/3):
GPIO43 prints the ROM boot messages and GPIO44 has a pull-up during boot, so either could look
like "ready" while the ESP32 boots. GP0/1 ↔ 43/44 stay soldered as corner pins, both inputs.

Open on hardware: the ESP32-S3's slave output through the GPIO matrix at 15.6 MHz (half a clock
is 32 ns for MISO). Bit errors would show as bad checksums in the cable's link report; the
fallback is `-DLINK_SPI_HZ=10000000`.

## ESP32 only? A probe instead of a guess (16 Nov 2026, not on hardware yet)

Question: can an ESP32-S3 answer the Dreamcast's W5500 SPI itself, so the RP2040 can go?
The SPI slave peripheral can't (reply data must be loaded before the transfer). A bit-banged
slave on one core with the dedicated-GPIO instructions can on paper: 4 cycles per poll,
8 per bit, 8 for the answer lookup, against 40 ns clock phases (~10 cycles).
`esp32/probe` measures it on a bare board (master peripheral and slave on the same pads);
`hardware/ESP32-ONLY.md` says how to read the result. Found while writing it:
* GCC kept all 21 header snapshots in registers and combined them after bit 21 (~30
  instructions with no look at the clock: a missed edge at speed). Fixed with a barrier per
  bit; check the disassembly after every change to dcspi_bb.h, like w5_header.
* The host test caught a slave that polled chip select once more after a frame end and lost
  the next frame when the gap was short.

## ESP32 only: measured, and the answer is no (16 Nov 2026, SuperMini)

Seven probe runs (`esp32/probe`, results in hardware/ESP32-ONLY.md). Wi-Fi off: clean to
13.3 MHz, 16 MHz fails, so no margin over the Dreamcast's 40 ns phases. Wi-Fi on: the
slave's core is paused ~40 ns a few times a second even with beacons only (not an
interrupt: masking levels 1-5 changes nothing), and 53 of 200 000 writes go bad at a
Dreamcast-like clock without any scanning. The RP2040 stays for W5500 and SD.
Lessons: check chip select in every clock wait; no flash writes while a core is held;
`pdMS_TO_TICKS(2)` is 0 at a 10 ms tick.


## ESP32 RAM, Quake 3 and DCNet (Nov 2026)

- The ESP32-S3 SuperMini has no PSRAM. With the USB modem on, the heap fell to 5 KB minimum and
  secure connections failed (`alloc(4437 bytes) failed`), so dreampi_dns.conf never loaded
  ("0 overrides"). Static RAM 195 KB -> 157 KB: Wi-Fi fast paths out of IRAM (on the S3, IRAM
  is heap), -Os, log text packed (17.5 -> 8.5 KB), serial monitor 8 -> 4.5 KB, DNS table of
  pending questions 16 -> 8; the DNS file is parsed while it downloads (was a 16 KB copy);
  one HTTPS connection at a time (tls_lock).
- Quake 3's master list needs the revival DNS. The user's router answered OpenDNS itself
  (113-byte reply, 0 answers): it intercepts UDP 53, so 46.101.91.123 was never reached.
  pubip.c now repeats the question over TCP; when that works, dnsd forwards over TCP.
- DCNet as in DreamPi's netlink.py/dcnet.rpi (firmware/dcnet_model.h, tests/test_dcnet.c checks
  the '~' fix against a copy of flyinghead's loop).

## Netlink, XBAND, Capcom, port forwarding, VPN data path (Nov 2026)

- netlink.py (eaudunord/Netlink, Oct 2026) ported to esp32/main/netlink.c; the dial strings,
  packet format (with gap recovery), STUN, ini and PPP delimiter fix are in
  firmware/netlink_model.h with tests/test_netlink.c (checked against the Python logic).
- DreamPi answers only PPP calls 8 s after the number; DCNet, Netlink and Capcom right away.
  The USB modem now does the same.
- lwIP's NAT port-map table defaults to 32 entries; DreamPi's list is 215 (2300-2400 TCP and
  UDP), so IP_PORTMAP_MAX=232 is set for the whole build (esp32/CMakeLists.txt).
- VPN: marking the tunnel netif as a NAT "inside" interface (napt = 1) makes lwIP skip NAT on
  packets forwarded into it, so the Dreamcast keeps its tunnel address + 1 as on DreamPi. The
  newest netif is searched first, so the call's PPP link wins over the tunnel subnet for that
  address.
- VPN profiles live in their own partition (vpnprof, 0x190000), so flashing a new merged
  image keeps them.

## Link self-test never reported; SD slot (Nov 2026)

- The self-test logged "started" and then nothing. link_task() takes `now` before reading the
  link, and an answer read in the same pass is stamped later, so `now - t_last` wrapped to a
  huge number: the test "timed out" right after it started, and its FAIL line was sent while
  the queue was full of test packets, so it got lost. The timeout compare is signed now
  (tests/test_link_test.c checks it), and the result line waits for room on the link.
- Debug log: the spi/w5500 lines only when the Dreamcast did something on the SPI bus, the error
  line only with errors, USB network counters at most once a minute; "offline: waiting" once,
  then only when a pin changes or every 5 minutes.
- SD slot: sdcard_model.h drives a real card in SPI mode as a second block source for the SD
  emulation (same contract as sdh_poll). tests/test_sdcard.c runs it against a simulated card.
  core1's W5500 path: instructions identical to the previous build (only literal addresses moved).
- VPN routes pushed by the server go into the tunnel through lwIP's route hook
  (esp32/hooks/dcl_lwip_hooks.h wraps ESP-IDF's own ip4_route_src_hook).

## Serial line queue, SD files over Wi-Fi, debug build RAM (19 Nov 2026)

- Lag on serial games during any download: everything for the Dreamcast waited in one line of
  bytes (ESP32 ring + 4 KB on the cable, ~12 KB = ~1 s at 115200), and a full ring made the PPP
  output sleep inside lwIP's own thread in 10 ms ticks (FreeRTOS at 100 Hz), stalling every
  network on the box. tests/test_serq_sim.c runs the real rules: a 20 Hz game update during a
  download waited ~1 s (4 s at 57600) before, ~0.12 s average / 0.19 s worst now, the line just
  as busy. Fix: whole packets wait on the ESP32 (UDP first, TCP in order), the cable holds ~20 ms.
- Building every variant caught a break the main build hid: room_sem existed only in the SPI
  build, so the UART-link ESP32 image did not compile. Build all variants after link changes.
- The debug build (runs from RAM) stopped linking after ~2 KB more code: the 32 KB capture
  buffer, aligned to its size, sits first in .bss at the next 32 KB boundary after the code,
  so crossing a boundary costs 32 KB at once. It is allocated at start now (16 KB fits today).
- SD slot: CMD18 streams for the Dreamcast's runs, bulk SPI transfers, CRC checked per block.
  The ESP32 shows the card's files (sdlink_model.h + sdfs.c); tests/test_sdlink.c runs
  ESP-IDF's FatFs over the link protocol on the host, against a FAT32 image.
- Later the same night: the first version of the queue made the cable refuse the ESP32's serial
  pieces above ~20 ms. A refused piece stops the whole link (the cable runs no transaction while
  it holds one), so the Dreamcast's own packets to the server waited too: up to 129 ms during a
  download in the simulation, which did not model the upstream at all. Now the ESP32 paces by
  time (serq_pace_t, the line rate from the cable's hello) and the cable takes what fits; the
  simulation measures the upstream and fails if it ever waits.
- **Serial never followed a game at 115200 (Nov 2026).** The game sent short bursts at 111607 baud
  to a wire at 57600; the cable measured 111186 once and then never followed, with framing errors
  piling up and the ESP32 echoing garbage. A meter window without 1-bit pulses reads half the rate
  (55800), 3 % off the wire, so it started a new candidate and reset the real one, every other
  window. The follow decision is now `abc_step` in baud_model.h: a window at a whole fraction of
  the candidate is ignored (a window can only read too slow), a faster one whose fraction the
  candidate is replaces it; test_baud covers the alternating case.
- **USB modem lost next to the cable (Nov 2026).** With both on a hub the modem was closed for the
  cable and its reopen failed at once ("not a modem this firmware can use"); at start the two
  raced (the modem opened with its status endpoint just before the cable took its channels). The
  modem driver now reads the cable state on every try, retries the open, closes a modem that was
  opened too early, and the cable gives the modem back if its own open fails in the end.
- **openMenu could not find the serial cable on the ESP32 (Nov 2026).** openMenu (unified branch)
  opens the serial port at 115200 (111607 on the SCIF) and sends "AT" twice, 600 ms each. The cable
  starts at 57600 (dcload's rate) and only the computer on its USB ever set another, so with the
  ESP32 as the host the line stayed at 57600, and returned there after every W5500/SD session; the
  two probes were over before auto-baud could follow. The ESP32 now sets link.serial.baud 115200
  whenever the cable routes serial to it (as DreamPi's serial port is set), and auto-baud follows
  111607 or 120192 from there.
- **Cable start rate 115200 (Nov 2026).** The serial line now starts at 115200 instead of 57600:
  what the Dreamcast uses for PPP over serial. A computer running dcload sets its rate when it
  opens the port, as before. test_serial_sim reproduces the old failure (openMenu's probe at 57600)
  and checks 111607/120192 against the PIO receiver's real sample points. The network simulation
  (esp32/tests/run-dcside-test.sh, ESP-IDF's own DHCP server and NAPT) gives DHCP leases with DNS
  192.168.98.1 and answers DNS for both broadcast-flag kinds, after a reconnect and for twelve
  new MACs: the "no DNS question after DHCP" seen on the console is not on the ESP32's side.
- **The 1200-baud touch is back, and the ESP32 updates the cable (Nov 2026).** 1200 baud with DTR
  low restarts the cable into BOOTSEL again (Arduino/picotool style; a terminal that only opens the
  port at 1200 keeps DTR high). The ESP32 uses it for a cable built into the Dreamcast: touch over
  EP0, then the boot ROM's PICOBOOT interface (the cable's own 3 USB channels), erase on first touch
  of each sector, write, read back, reboot. test_uf2 writes the real build's .uf2 into a simulated
  flash and compares it with the .bin.
- **The page's top bar changed size by itself (Nov 2026).** Mobile browsers enlarge text in wide
  blocks ("font boosting"), and the bar's length changed every second. text-size-adjust:100% and a
  fixed size for the link text and the device list; the list only names what is connected.
- **Zero stack: sense wire on GP29, SD card CS on GP14 (Nov 2026).** The two swapped places so the
  sense resistor sits next to the 3V3 pad and its diode (the console's 3.3 V goes through a Schottky
  into the Zero's 3V3, see hardware/ESP32.md, Power). Both stay in the "never solder" positions of
  the stack table. The Dreamcast pads are GP9-13 only; the "pins changed" logic reads the sense pin
  as bit 5 (`dc_pads_sig`), so SD chip-select activity on GP14 no longer shows up as a pad change.
  Static asserts keep the two pins and the Dreamcast pads apart. The 10 kΩ may be 4.7-15 kΩ: it
  forms a divider with the pin's own pull-down (50-80 kΩ) and must leave more than about 2.3 V.
- **A network switch of its own, and the DC API on the box (Nov 2026).** Most games cannot change
  the dialled number, so the choice DCNow! / DCNet no longer hangs on `*69`: the page's top card
  has two buttons (DCNow! is the default), the choice applies from the next call, and `*69`
  stays as an extra way into DCNet while DCNow! is selected (tick box). The same choice is
  `call net.select dcnow|dcnet` in `POST /dcapi` (the dc1 language of DC-DreamDash, so openMenu
  and the other devices see a DreamPi and this box the same way), `POST /dcnow` and `/dcnet`
  (openMenu's buttons; a request with another site's Origin is refused), `GET /tag` and
  `GET /openmenu/poll`. The box also offers `wifi.*` in dc1 so the console can set up the Wi-Fi:
  `call wifi.scan`, `get wifi.scan.*`, `set wifi.pass ...` (write only, RAM until the join),
  `call wifi.join <name|#n>`. A scan makes the radio leave its channel for 2-3 s: the page refuses
  while a Dreamcast session is active, the API (the Dreamcast asked) does not. Not kept:
  `get events`; dc1 lines are trimmed, so a password with leading or trailing spaces cannot be
  set that way. Built and host-tested only: not tried on hardware.
- **One pin map for the stack and the stripboard (Nov 2026).** The zero-stack SD card's MOSI moved
  GP27 -> GP15 (SPI1 TX is also on GP15, the driver and its speed are untouched; the Pico layout
  keeps GP27), the link's DR line GP2/GPIO1 -> GP8/GPIO7. The W5500 stays on the ESP32's native SPI pins
  (GPIO12 SCLK, 11 MOSI, 13 MISO, 10 CS, 9 INT; GPIO9 is free now that GP15 is not soldered).
  Moving it to GPIO9-13 in header order was tried on paper and dropped: it puts MOSI, CS and
  MISO through the pin matrix (about 26 MHz limit on MISO, less margin at 20 MHz). Effect: the six link
  signals are one straight run GP3..GP8 over GPIO2..7, all SD pins and the sense wire sit on the
  Zero's left pads (GP14, 15, 26, 28, 29), and every pad pair that must not be joined is used.
  GP15 used to be the soldered "strength" pin, and the link-init loop that set GP8/GP15 to plain
  inputs would have turned MOSI into an input: it now covers GP0-2 only. `tests/test_pinmap.c`
  reads main.c and sdkconfig.zero-stack and checks hardware-SPI capability, uniqueness and the
  stack geometry.

## USB modems other than the first one (2026-11-27)

The modem driver only opened interface 0 by exact VID/PID, only knew `AT+VSM=1,8000` and said nothing
about what it had found. Now: every openable interface 0-7 is tried and the one that answers `AT`
is kept; voice mode comes from the modem's own `AT+VSM=?` list (`usbm_vsm_pick`, tested), with the
usual codes (1, 128, with and without the extra fields) as fallbacks and `AT+FCLASS=8.0` after `8`;
the log names the modem (`AT+GMI`/`AT+GMM`). Host-tested parsers and a firmware build only: no other
modem was available, so modems with odd voice commands (e.g. USR) may still need a log from a user.

## ESP32 memory plan (2026-12-13)

The memory reports of 0.5.0.1/0.5.0.2 (5 min into a Quake III session): internal RAM lowest 16 KB
and 8 KB, PSRAM lowest 108 KB and 12 KB. On 0.5.0.5 dccheck's download from GitHub ended after 0
and 15 KB: a 16 KB TLS record found no 16 KB of internal RAM. The plan, with PSRAM now required
(the S3FH4R2, docs/GUIDE.md), so that ESP-IDF's PSRAM-first defaults apply:

* Internal RAM keeps only what must be there: Wi-Fi's DMA buffers (8 receive, 8 fixed send copies:
  before, up to 16 send buffers were taken on demand), the SPI link's buffers and interrupt data,
  and the stacks of tasks that touch the flash (http/https servers, update, sesslog, tracelog,
  leds, dcnow via the DNAT rules, cloudsave, link_rx for speed).
* PSRAM: all of mbedTLS; the static variables of main/ except link.c, main.c, leds.c and the USB
  files (linker.lf, CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY; lwIP's and Wi-Fi's own too); the
  stacks of 19 flash-free tasks (task_ext in main.c); mDNS. Static internal RAM went from 157 KB
  to 105 KB at the build; about 57 KB of stacks and every TLS buffer leave it at run time.
* PSRAM budget: the traffic log 768 KB (was 1 MB), the session ring 384 KB, save backups' buffers
  (~300 KB when on), dccheck no longer held: it goes from GitHub to the Dreamcast as it comes.
  ext_alloc no longer falls back to internal RAM, and the traffic log never does.
* The memory report now comes 90 s after start and every 5 minutes (sessions are short: the box
  restarts with the Dreamcast), with PSRAM's largest block and a * on stacks in PSRAM.

0.5.0.6 crashed at start and rolled back to 0.5.0.5: lwIP's TCP ISN hook asserts that the stack
is not in PSRAM (with core locking, connect() runs lwIP in the caller's task). The tasks that open
TCP connections (portfwd, pubip via DNS over TCP, dnsd, dcnet, nl_cfg, usbmodem via Netlink, the
dccheck download) are back on internal stacks, and every TCP connect asks tcp_ok_here() first, so
a mistake gives a status line instead of a crash.

## Speed tests, W5500 line test, a crash after a call (2026-12-13, 0.5.0.8)

* 0.5.0.7 restarted once after a serial call: a packet from the home network was routed into the
  PPP interface of the call that had just ended (dclan's in_nif still pointed at it; lwIP had freed
  the PPP state). dclan_route and ppp_output_to_dc now refuse an interface that is down.
* The W5500 line test failed 44/48: "one every 2 ms" was really one per 10 ms FreeRTOS tick, and the
  first datagram went missing every run. burst.c paces on esp_timer now, the Ethernet ways at
  50 KB/s (the integrity test, not the speed), and dccheck names every missing datagram.
* Speed: dccheck asks the box for steps of rising rates (DCSPEED; serial and modem around the line
  rate, Ethernet ways 25-1200 KB/s): the fastest step that arrives whole is speed.down; DCUP sends
  as fast as KallistiOS can for speed.up; /api/speedtest measures the box's own Internet over the
  uplink in use (Cloudflare's speed test), box.uplink in the report.
* Auto-baud: a candidate at half the wire rate with 4 or more framing errors since it began follows
  after 2 agreeing windows instead of 3 (dccheck's 57600 step took 6-9 tries).
* memory: a status line within a second of each new low (PSRAM below 256 KB, internal below 48 KB).

## 2026-12-13: W5500 late reads in Quake 3 (cable)

* Quake 3 over the W5500 had a worse lagometer than over serial with the same packet timing from
  the box. The cable counted 107 late reads in the match and 3 RX resyncs (RX_RD beyond the data
  or inside a frame: frames dropped). The first 8 late reads were all Sn_CR (0001 bsb1) right after
  the Dreamcast wrote a command there: KallistiOS's exec_cmd writes CR and reads it back at once,
  and the cable ran SEND/RECV (copy, pointer and RSR work) in the ~0.6 us between, so the read's
  first byte missed its clock.
* Fix: SEND and RECV are kept pending (w5_pend) and run after the next frame's answer has gone
  out, or before any frame that is not Sn_CR, or in the bookkeeping. The Sn_CR read-back answers 0
  either way, and every other register sees the command done. The header path gained one load and
  branch before the answer (compared with objdump); OPEN/CLOSE and the rest still run at once.
* The SD shifter realign in the bookkeeping now waits while the W5500 socket is open (sd_locked),
  so it can not start as a header comes in.
* Diagnostics: the late-read count is kept per register (8 slots, after the frame, out of line),
  printed as "late reads by register" so the next log says which reads are still late.
* tests/test_w5500_defer.c: KallistiOS's receive and send loops with random arrivals give the
  Dreamcast the same bytes with the command deferred as with it run at once; running it only at
  the bookkeeping fails (bad RX_RD).

## 2026-12-13: speed up to 1562500 on serial, a speed menu, the W5500 speed up

* The cable's auto-baud stopped at 400000, so a Dreamcast at 520833, 781250 or 1562500 (the SCIF's
  fastest, Pclk/32) was never followed. It now follows every SCIF rate up to 1562500. The
  simulation (test_serial_sim) walks 57870, 260417, 520833, 781250, 1562500, 120192 three times
  (each step under 2 s) and runs 200 PPP frames each way at 1562500 without a loss.
* dccheck: the serial test's AT ladder goes to 1562500 and back to 115200, and after the network
  checks it calls again at 1562500 for the line test and the speed down and up. A speed menu
  (Left) runs each way's speed on its own (serial: a call at each of 115200 to 1562500) or all of
  them; the switching test changes to 1562500 too.
* speed.up over the W5500 said 949 KB/s with 115 of 36828 datagrams arrived: KallistiOS's
  sendto returns success when the W5500's send buffer has no room (w5500_tx drops), so "as fast
  as it sends" was no measure. The Dreamcast now paces steps of rising rates itself and the box
  counts per step (DCUP byte 9 'S', byte 10 the step; DCUPRES lists step:count:bytes:ms).
* In the same run the ESP32 lost the link for 3 s ("nothing heard for 3 s"): the cable refused
  link packets while the emulated W5500's receive buffer was full (the Dreamcast sending, not
  reading), and a refused packet holds the whole link, both ways, so the Dreamcast's datagrams
  could not leave either. The cable now waits at most 20 ms for room, then drops the frame as a
  real W5500 does ("dropped after 20 ms full" in the w5500 status line).
* The box's line rate for serial tests is now the rate on the wire (the cable's report), not the
  port's set 115200. The BBA's speed down steps go to 4800 KB/s.
* Still open: udp.burst over the W5500 loses 4-6 of 48 even at 50 KB/s, speed.down's first step
  3 of 25, ping.box.512 1-2 of 5; the drops are not in the ESP32's counters yet, and the cable
  reports no late reads in those runs.
* Two hangs on 0.5.0.9 (sessions 4 and 5): the second serial run stopped after box.uplink, before
  its report reached the box (KallistiOS's blocking send waits for room with no end), and the SD
  "all" test stopped after sd.after_isp while saving DCCHECK.TXT. dccheck's HTTP now never blocks
  (non-blocking socket, 10 s for the connection, a deadline for the rest), the report is tried
  twice, and the report and SD save show each step on the screen. On the box, the report upload
  and the page's SD upload give up after ~15-20 s of silence instead of holding the web server's
  one task (and, for the upload, the card) for good.
* The W5500 line test lost every fifth datagram at 20 ms spacing (16,21,26,36,41,46; 8,13,18):
  a ~100 ms pause on the way. Most losses were the box's own drops (out_dropped 1411 after two
  runs), the link queue to the cable being full. The queue is now 32 KiB (in PSRAM), the line and
  speed tests say how many frames the box dropped, and the cable reports a main-loop step over
  20 ms ("the slowest main-loop step ... took X ms (step)"), to find the pause.
* With the Sn_CR fix (0.5.0.9) late reads fell from 107 in a Quake match to 1-9 per dccheck run,
  all Sn_TX_FSR/Sn_RX_RSR safe double reads (0020, 0026) ~2700 cycles after the previous frame.

## 2026-12-13: an automatic test run; serial up to 781250 clean, 1562500 loses toward the Dreamcast

* Session 6 (0.5.0.10): serial calls at 115200, 230400, 520833 and 781250 carry the line test and
  the speed down and up without loss (0-1 datagrams in a few runs). At 1562500 the Dreamcast's sends
  arrive (speed.up 129 KB/s without loss) but 13-15 % of what goes to it is lost at every rate
  offered, even at 71 KB/s: bytes lost in the Dreamcast's receiver (KallistiOS's SCIF at 8-byte
  trigger leaves ~51 us to empty the FIFO), not the line's speed. Still open.
* The box answered a repeated "DCUPEND" (its first answer lost at 1562500) with zeros: the counts
  now stay until the next test, and the line is said once.
* The box cut every Dreamcast report at ~5.5 KB (DCLOG_MAX 6144): a speed run's report was cut
  short. Reports may now be 24 KB (PSRAM), 10 of them kept.
* W5500 after the bigger link queue: udp.burst 48/48 and 47/48; the box drops frames only in the
  overloaded top steps. speed.down still loses 4-16 % in the low steps with nothing dropped in the
  box or the cable: the next place to look is the Dreamcast's side (KallistiOS's receive).
* The owner asked for hands-free testing: dccheck's automatic test run (README), the box's
  /api/testplan (dcprog.c) and a page button. The plan is tools/dccheck/testplan.txt, so the next
  run's steps are chosen with the code that needs them.

## 2026-12-17: the first automatic test runs (0.5.0.12)

* Run 1, serial: every rate but 115200 failed. The cable had run 18 hours: its auto-baud hold-off
  tested `(int32_t)(now - until) < 0`, true again for 35.8 minutes in every 71.6 once `until` is
  stale, so the cable did not follow the Dreamcast (it followed again at the minute the window
  ended). The SD slot's search and the link's "damaged" light had the same flaw. deadline_model.h
  clears a deadline once passed; tests/test_deadline.c runs 18 hours of wraps.
* Both runs: the box crashed in "speed w5500" (stack overflow in linetest, 4096): 8192 now (PSRAM).
* W5500 speed.down lost 3-8 % at 25-600 KB/s while the box dropped nothing, the cable handed
  over every frame it got and the Dreamcast RECV'd them, with no RX resync: the datagrams die in
  KallistiOS, which drops a bad UDP or IP checksum without a word. dccheck now reports KallistiOS's
  own counts around the speed tests (kos.drops): bad UDP checksums there mean bytes damaged on the
  wire (the MISO timing), none mean the loss is elsewhere in KallistiOS.
* The link to the cable went down for 3 s in W5500 steps: 246 frames dropped after a 20 ms wait for
  room each held the whole link ~5 s in all. The wait is 5 ms now.
* Both runs stopped in "sd files": after the FAT test the W5500 came up (DHCP OFFER read) and the
  Dreamcast went silent. Not found yet; left out of the next plan.
* Test plans can now name single checks per step ("w5500 udp.burst speed kos.drops"); shared logs
  hide the Wi-Fi name, the public address, the box's IDs and half of each MAC (a page setting, on).

## 2026-12-17: the page's home list in rows; the *69 prefix removed

* The owner asked for a cleaner page: the `*69` choice (with DCNow! selected, a call starting with
  *69 still went to DCNet) and its tick box are gone; the network switch alone decides. A box set to
  the old prefix mode starts as plain DCNow!.
* "Internet for the Dreamcast" on the home tab was one block of text; it is a row per part now
  (serial PPP, W5500 cable, USB modem, VPN, DCNow!, DCNet, Netlink, DNS, home network, port
  forwarding): the name, a coloured state, and the numbers in small text under it. Nothing dropped.

## 2026-12-17 (evening): the auto-baud hold-off, again

* The automatic run on 0.5.0.14, 53 minutes after power-up: every serial rate but 115200 failed
  (ser.at, the 1.5M call, the speed menu's calls, the switching test). The cable measured the
  Dreamcast (`DC transmits at ~57705 baud ... wire 115200`) and never followed.
* The hold-off (no following for 1.5 s after a host speed change) is set at power-up and looked at
  only in serial mode. 0.5.0.13's deadline_model cleared a passed deadline only when looked at; looked
  at for the first time 36-72 minutes after power-up, `(int32_t)(now - until)` had wrapped and it
  read "ahead" for the rest of that half hour. Runs close to power-up worked, which hid it.
* deadline_model now keeps the start and the duration and compares the time since the start
  (unsigned): looked at late it is past. test_deadline gained the late-first-look case (the old
  version held 9198 of 9253 such checks).
* Same run, W5500: kos.drops counted 218-261 UDP datagrams with a bad checksum per run, about the
  number missing at low rates: the bytes are damaged on the way to the Dreamcast (the cable's MISO),
  not lost. Next: MISO timing.
* The run did not start by itself (the owner pressed Right). dccheck read "armed" only inside its
  newer-dccheck check, and only with a plan in the same answer; the box fetched GitHub's plan anew
  each time, so a slow GitHub took the armed flag with it. Now the box keeps the last plan it got
  and serves that copy when GitHub does not answer, and dccheck counts "auto 1" on its own and asks
  again (up to three times) when the plan did not come.
* The owner: the box and cable are now on their own USB supply, no longer switched with the Dreamcast,
  so they stay on for hours. That is why this showed now: powered with the Dreamcast every test ran
  seconds after power-up. Every time comparison in the cable, the box and dccheck was checked:
  the SD-busy window of the slot card (3 s after power-up and every 71.6 min), the LED's data dips (stopped
  for 24.8 days after an idle), the box's recent-request list (dclan, 24.8 days) and its DNS cache (an
  answer asked for again 49.7 days on read as fresh) are fixed the same way; dccheck uses a 64-bit clock.
  test_serial_sim used its own floating-point hold-off and could not see it: it now uses deadline_model on
  a 32-bit clock and walks the ladder 2 s, 53 min and 18 h after power-up (the old code: 0 of 18 at 53 min,
  as on the console).
* iPhone: the page saved to the home screen has no back button; the session log download replaced the
  page. Downloads there go to the share sheet now (the page stays); .DCI save links got a file name.

## 2026-12-17 (night): 0.5.0.15 on the hardware: serial fixed; what is left

* The automatic run on 0.5.0.15: serial passed at every rate, the switching test 17 of 17, SD read.
* Serial at 1562500 still lost 12 of 48 line-test datagrams (none damaged), and the speed test's whole
  answer at that rate. The box's serial queue counted 116 drops in the session, but the tests only said
  where the W5500's losses were: line and speed tests now say how many the box dropped itself on the
  serial and modem ways too, so the next run shows box or Dreamcast.
* After every W5500 speed test the box took the cable's link for down (nothing for 3 s): the 5 ms wait
  for room in the emulated receive buffer began again for every frame of an overflow, 384 of them.
  Only the first frame of an overflow waits now; the rest are dropped at once until a frame fits.
* KallistiOS still dropped 220-230 datagrams per W5500 run with bad UDP checksums. The cable can now
  hold each MISO bit back after the Dreamcast's rising clock edge (w5500.miso.delay, 4 ns steps, the
  delay field of the two `in pins, 1`) or answer 8 ns sooner (w5500.miso.sync off); a setting goes back
  by itself 30 s after the last change. dccheck's "w5500 miso.sweep" tries the default, fast, then 1-8
  cycles with 256 datagrams each, stops past the edge, and names the best. pio_sim: the default and up
  to d7 (fast9) read right at KallistiOS's fastest 80 ns bits.
* The USB modem was "not a usable modem" after every update: between calls the box keeps it in voice
  transmit (the dial tone), the modem keeps that over a restart of the box, and took "AT" for sound.
  Before the first AT the box now drops and raises DTR, ends voice transmit and receive (DLE ETX, DLE !),
  and tries the +++ escape if that was not enough.

## 2026-12-17 (late): faster speed changes; dccheck on the VMU

* The owner: 57600 took 2.8 s to switch to, the other rates 1.6 s. Nearly all of it was gathering pulses
  (a 16-pulse window, "AT\r" gives ~10, ~2.7 tries a second), not the agreement rules: the half rate
  needed one window more than the rest (a 115200 window without 1-bit pulses reads as 57600, so it needs
  more proof). Tried in test_serial_sim: 12-pulse windows cut every step to 0.4-1.1 s, 57870 from 1.9 to
  1.1 s, with every safety case passing; 10 and 8 followed a real 115200 Dreamcast to 57600 (openMenu's
  probe) and misread 1562500. Also: 3 framing errors since a candidate began are proof the wire is
  wrong, and then one usable window follows (two stray errors are not). One clean faster window alone
  also misread 1562500: faster still needs two.
* dccheck shows itself on a VMU (KallistiOS vmu_fb, 4x6 font, 12 x 5): menus as text lists (triggers
  scroll), the running mode, step and newest line, and a checkmark with pass/fail/skip at the end.
* The page lost the box now and then during dccheck's runs. Not memory: PSRAM's lowest (7.8 KB) was
  before the run (the run clears the session log, and the watch that says such a low at once said
  nothing in it). The web server keeps 4 connections and closes the least recently used for a new one;
  the Dreamcast's many short requests can push the phone's out. The box now says when all are in use
  and whose they are (to decide on more sockets from evidence: 24 are shared by everything), the page
  shows "reconnecting..." and says it lost the box only after three missed polls, and a poll gives up
  after 6 s.
* 0.5.0.16 on the console: the USB modem was found and answered (the wake-up before AT works), but ATA
  came 51 s after the dial and no PPP followed; after that modem call every switch to serial failed
  (the cable saw no byte from the Dreamcast at all), where 0.5.0.15 passed 17 of 17: the plan now runs
  the switching before the modem to tell. The MISO sweep's results were all dropped by the plan's
  filter (named miso.*, the step said miso.sweep): now miso.sweep.*; "fast" (sync off) broke the W5500
  (garbage MAC, 26 resyncs) and goes last.
* The cable link went down (3 s) after every W5500 speed test: during the fastest upload the cable's
  queue to the ESP32 filled with the Dreamcast's frames to within one packet; the box's hello then found
  no room for its answer, the cable held it, and a held packet stops all transfers, the only thing that
  drains the queue. Bulk now leaves room for two packets (link_model.h link_bulk_ok); test_link checks a
  control answer always fits.
* The modem "51 s": ATA went out after 8 s as meant (the monitor stamps a line when the next arrives); the
  two modems then trained for 44 s and settled on V.32bis 14400: a poor line between them.
* The owner has an LVI and games usually connect at 33600 (now and then 28800 or 14400); KallistiOS's
  driver asks V.8 automode for the highest rate too, so the 14400 call was a bad one, not a limit. The
  box now logs how long the modems trained, the bytes each way in the call (926 from the Dreamcast in the
  whole session: PPP never came), and the modem's own report on the call (AT#UD: line quality, levels,
  retrains, why it ended) after each hang-up.

### 2026-12-17: dccheck's modem step hung (session 5, 0.5.0.17)
The box's USB modem trained 25 s and said CONNECT 33600; the trace has not one byte from the Dreamcast
after it, and the box hung up after 90 s without PPP. dccheck never came back: KallistiOS's ppp_modem
device loops for ever in tx while the modem takes no bytes (its own FIXME), holding libppp's lock, and
ppp_connect waits on a semaphore with no time limit. dccheck now gives libppp its own modem device (tx
gives up after 1 s without progress or when the carrier drops, bytes counted each way), a 45 s
watchdog ends ppp_connect, the Dreamcast hangs up, and the result modem.data says what its modem took
and gave. A line that did not come up in the automatic run sends its report over the W5500.
Same session: MISO sweep d0-d4 all lost 5-8 % of 1 KB datagrams to bad UDP checksums, the same at
25 KB/s as at 600 KB/s, while everything up from the Dreamcast arrived whole: the sample delay is not
it. d5 broke the box's answer to the setting itself (the cable had logged it): reported as the edge.

### 2026-12-17: what damages the W5500 reads (analysis; edge setting and raw read test added)
Facts (sessions 4-5): 5-8 % of 1 KB datagrams to the Dreamcast fail KallistiOS's UDP checksum, the
same at 25 KB/s as at 600 KB/s, the same at MISO delays 0-4 (16 ns apart); everything the Dreamcast
sends arrives whole; the link to the box has a CRC (crc_bad 0); 0 burst underruns. The one damaged
byte ever seen up close (net8f): a length 0x45 read as 0x44, its last bit read as the next bit.
Cause, most likely: KallistiOS's scif_spi_read_data stores CLK high, then loads SCSPTR2, with
interrupts on (no irq_disable in scif-spi.c or w5500_adapter.c). An interrupt between the store and
the load makes the load microseconds late. The cable has already put out the next bit right after the
rising edge (the change that fixed the probe in October), so the Dreamcast reads bit j as bit j+1:
one wrong bit wherever the two differ. That fits each fact: per-packet loss set by the time a read
takes (~1.5 ms per KB x a few hundred interrupts a second x the share of time between store and
load), not by the rate offered; no change with a few ns of delay; writes never sample anything; the
net8f byte. A real W5500 changes MISO at the falling edge, which comes only after the load, so it
never sees this. pio_sim now runs such an interrupt at every bit: rising edge reads 0x0c/0x00/0x05 for
0x04; falling edge reads right at every bit.
The cost of the falling edge: the next bit must be out within KallistiOS's short low phase (one store,
~40 ns). pio_sim: the falling edge reads right if the Dreamcast samples from 28 ns before its rising
edge on (36 with sync off, 80 ns bits); the rising edge up to 18-20 ns after. Where the real sample
point is decides it, and the October numbers do not settle it, so the cable gets a setting
(w5500.miso.edge rise|fall, two instruction pairs swapped at run time; back to rise 30 s after the last
change like the others), and dccheck's "w5500 miso.sweep" measures each of rise, fall, fall+sync off:
the raw read (a 1 KB pattern in the TX buffer read back 400 times with KallistiOS's own burst read,
interrupts on and then off, every wrong bit checked against its neighbours) and the line test.
Expected if this is the cause: rise/irq has wrong reads, almost all "as the next bit"; rise/noirq none;
fall/irq none, if the falling edge is in time. If fall breaks the reads instead, the sample point is
earlier than pio_sim assumes and the fix moves to KallistiOS (interrupts off per byte in
scif_spi_read_data), which only helps programs built with it.

### 2026-12-17: session 6 (0.5.0.18)
- The modem step ended (no hang); CONNECT 33600 after 25 s of training, but the Dreamcast's modem sent
  14 bytes in the 27 s call and the box none (the PPP server waits for an LCP request). The step's own
  report never came: KallistiOS left net_default_dev on the unregistered PPP interface and the W5500's
  net_init asked DHCP there (dccheck: net_fresh forgets an unregistered default before net_init).
- The MISO sweep's rise + sync off broke the Dreamcast's writes (its own address went out as
  192.84.98.2): only SCLK skips the synchronizer, so MOSI is read out of step with it. The new sweep
  has no sync-off setting.
- Keys: dccheck dialled 111, the box heard 11 (session 5: 1111); openMenu loses the first key too.
  The box now logs when each key came after the dial tone started; dccheck dials 7 digits.

### 2026-12-17: session 7 (0.5.0.19): the raw read test
KallistiOS's own burst read of a 1 KB pattern, 400 times each (wrong reads / wrong bits):
rise, interrupts on 30/36; rise, off 23/27; fall, on 31/39; fall, off 21/28. So neither interrupts nor
the MISO edge is the cause: about one wrong bit per wrong read, ~6 % of 1 KB reads, whatever the
cable does. Most wrong bits equal the next bit, none the bit before (the rest of the line was cut by
report.h's 72 characters). Line test: rise 17, fall 11 bad of 256.
Next (branch raw-detail): short names so nothing is cut; next/prev/both/none; wrong bits by bit
place and by byte place in the 4-byte groups of scif_spi_read_data's unrolled loop; the first six wrong
bytes with their neighbours; and dccheck's own slow read (interrupts off, ~10 register reads a phase,
RXD sampled where each mode holds it still). A slow read that is clean puts it on when KallistiOS
samples; one that is not puts it on the signal.
Modem: the Dreamcast's modem took 451 bytes to send at 33600, the box's got 14, none went back (the
box waits for an LCP request). The step now tries again at 14400 (V.32bis) with its own dial.
Keys: 1111111 heard as 11111; the first two lost, the rest 200 ms apart (one 99).
Page: in the home-screen web app the session log's share sheet was refused (iOS needs the tap; the
fetch had used it up) and nothing showed; now a "Save" button appears when that happens.
- 1562500 (session 7: 13 of 48 lost after the box, ser.call fine): KallistiOS's serial ring (scif.c) is
  1 KB, filled by the receive interrupt and emptied only when libppp's thread runs; at 1562500 it fills in
  6.5 ms while the scheduler switches threads at 100 Hz (10 ms). rb_push_char does not check for a full
  ring, and the "pause" it signals (SCSPTR2 = 0x20, CTS) is on a line the cable drives low itself. dccheck
  now counts what the Dreamcast's port took (ser.dcrx: PPP frames good / bad FCS, reads that found the ring
  full or paused) and the plan's "speed serial 1562500" runs that rate at 100 Hz and again at 1000 Hz.
- The plan is now a short run on these two faults (W5500 raw read in detail, 1562500 twice, a W5500 check).

### 2026-12-18: the MISO pad as a test setting
The adapter: an 8 cm ribbon, one ground for every signal and device. Green "W5500 Lite" modules are
said to fail over the rear serial port where the bigger blue ones work (no decoupling, weaker signal
integrity), and October's fast slew / 8 mA broke cable->DC reads: how the MISO pin switches may be the
cause, not when. The cable gets w5500.miso.drive 2|4|8|12 and w5500.miso.slew slow|fast (GPIO pad of
PIN_TX; back to 4 mA slow 30 s after the last change with the other MISO settings); dccheck's sweep runs
the raw read (irq / noi / slo) and the line test at 4, 2, 8, 12 mA slow and 4, 12 mA fast, and waits out
a setting that breaks the link instead of ending. Results miso.sweep.<r4s|r2s|r8s|r12s|r4f|r12f>[.irq|.noi|.slo].

### 2026-12-22: code review: the MISO delay and edge never reached the hardware
PIO instruction memory is write-only on the RP2040 (INSTR_MEM: ACCESS "WO"). w5__patch and w5__swap read
the loaded instruction back first, did not recognise the value and returned: from 0.5.0.16 to 0.5.0.21
"MISO timing now N cycles" and "MISO now at the falling edge" were said but not done. Only sync off
(another register) and the pad settings did anything. pio_sim swapped the instructions itself, so the
tests could not see it. Withdrawn: "neither the MISO edge nor the delay decides it" (sessions 5-7), and
with it the reason to suspect the ribbon, the ground and the drive strength.
What the sessions do say: every wrong bit whose kind was reported equals the next bit, none the one
before (4 runs, 130 bits). Noise would give both. A load of RXD that comes >= ~40 ns late gives exactly
that with the rising edge (pio_sim: 0x04 read as 0x0c / 0x00 / 0x05); with interrupts off a quarter
fewer, so most stalls are not interrupts (a cache line fill or memory refresh would do: not measured).
With the falling edge pio_sim reads right at any stall up to 1 us. Whether the bit is out in time in the
real clock-low time is the open question (October: "seen one clock late"); the sweep now measures it.
Now: the program as loaded is kept in RAM and only written (w5_miso_model.h, tests/test_w5_miso.c); the
status line says what is set; sync off covers MOSI too, so the two stay in step. The sweep: r0, f0, f0n,
r8, p2, p12.
Also seen, not changed:
- sd_spi.pio puts MISO out at the rising edge too: the same late load damages serial SD. KallistiOS
  checks the CRC and repeats the whole read once, silently, so "0 failed reads" does not mean clean.
- 10-19 SD restarts during dccheck's 1 MB read, none of them inside a read (rd_cut 0): not explained.
- A bad RECV pointer drops every buffered frame; the cable knows the true frame boundary (its own
  rx_rd plus the length it wrote there) and could step over just the one.
- scif.c's ring does not check for full, and its pause (CTS driven low) is hidden because the cable
  holds that line low too; through the 1k the cable could look for it.

### 2026-12-22: serial above 500k: a bug in KallistiOS's receiver, and a second loss at 1562500
From sessions 5-7: the box dropped none in the line test. At 520833 and 781250 now and then exactly one
datagram is missing, the last (47); at 115200 and 230400 never. At 1562500 the last one and 9-12 more.
- The last one: scif.c's rb_cnt-- in the reader is not protected from the rb_cnt++ in the interrupt
  (dccheck.elf of 0.5.0.21: load at 8c0435f4, store at 8c04360c). Bytes counted away stay in the ring until later
  ones come: the end of the last frame never does. A model of that ring with the instruction count of
  the binary gives the pattern (115200 none; from 520833 on 47 of 48, the last missing, depending on the
  reader's pauses); with a safe count 48 of 48 at every rate. It hits every KallistiOS program that
  reads serial by interrupt; dcload and official games have their own code.
- The others at 1562500: not explained by it. The candidates are the port's 16-byte FIFO (77 us from the
  trigger) while another interrupt runs, and the 1 KB ring (6.5 ms). The missing ones lean towards every
  second datagram, as the 60 Hz screen interrupt would hit them, but that is weak (p about 0.06).
- dccheck now has its own receiver (sr_irq): no shared count, 8 KB, overruns counted. "speed serial
  <rate>" runs KallistiOS's (@1.5M) and then its own (@1.5Mf); it replaces the 1000 Hz run.
Also run: all model tests under the address and undefined-behaviour checkers (no faults; two tests do not
free their memory) and cppcheck over box, cable and dccheck (nothing real).

### 2026-12-22: KallistiOS's modem: a lost digit, and a call that carried nothing

* **"14 bytes from the Dreamcast" were none:** `\r\nNO CARRIER\r\n` is 14 bytes, the box's own modem's. The count
  leaves it out now. The "drop" after 27 s was dccheck hanging up after its PPP gave up (33 s).
* **The same calls worked on 2026-12-16** (0.5.0.12: 33600, PPP up, every test passed), with the same KallistiOS
  driver, so it is not dead, it depends on something. Both runs: the Dreamcast's modem says "connected" 6-7 s
  before the box's says CONNECT. In that gap the box's modem still looks for error correction (V.42/MNP), which
  KallistiOS's modem does not do and games do; PPP starts right in it, and its 7E is the flag of V.42's frames
  too. In the good run PPP came up 0.3 s after CONNECT, so the bytes got through the search. **Likely, not
  proven.** For the test run: dccheck stays quiet for 10 s after connecting; the box answers the call after one
  that carried nothing without error correction (AT\\N0, once); dccheck reports its modem's RTS, CTS, carrier and
  send buffer, which tells "never sent" from "sent and thrown away".
* **Lost digits:** a fault in `modem_dial`, see docs/upstream. dccheck writes the keys itself and dials 1234567,
  so the log shows which one is lost; its second call uses KallistiOS's dialling.

### 2026-12-22: the virtual SD card

* The unfinished model had: paths with a leading slash (nothing matched, everything was stored again); block 0 read
  from an empty table entry (0 meant "free" too: no partition table after the first commit); a table that lost
  entries when others were taken out.
* ESP-IDF's FatFs was happy then. **KallistiOS's own FAT driver** (built on the PC, `firmware/tests/kosfat`) was not:
  it writes a cluster of zeros for each new folder (held for good: full after 15 games), and a file's data before
  its size (a commit in between lost the first 4 KB).
* KallistiOS starts the card over (CMD0) after a failed read, still mounted: the card must stay as it is then. Only
  a CMD0 with nothing before it is a new start.
* PSRAM: about 300 KB while on, 220 KB more during a commit; 550 KB are free with nothing going on, but a dccheck
  run went down to 12 KB (0.5.0.19). **To check on hardware:** the memory report with the card on. (2026-12-23:
  it did not fit; see there. It may stay on for the automatic run since 0.5.0.26.)
* The box handles one thing at a time: a read during a commit waits (the first image takes longest: every block is
  packed). openMenu asks again on a failed restore. The status line says how long a commit took.

### 2026-12-22: the Serial VMU images in the cloud

* One slot is one folder, `@<serial>.SLOT<n>.VMU`: the newest image under its own name (ready for a real SD card), the
  last five as `old<k>.VMU`, state.txt last. An upload that breaks off leaves what state.txt speaks of whole.
* The trap was openMenu's own way of working: it writes the VMU back over the slot at the next start. An image from
  the cloud put into that slot while the game runs would be lost without a word. So the slot LASTDISC.TXT names takes
  nothing; after the backup it is a conflict, and the other image goes into a free slot of the game.
* Memory: the sync's buffers are only there during a sync, and a block the Dreamcast wrote only while it is held.
* Known limit: a WebDAV folder list is read up to 32 KB (roughly 60 folders); images beyond it are still sent and
  compared, but new ones from another box are not seen.

### 2026-12-23: the program made smaller

The ESP32's program had 47 KB (3 %) left of its 1472 KB slot; now 137 KB (9 %). The web page (65 KB, now 23) and the
VPN profiles (33 KB, now 18) go in gzipped; a browser takes the page as it is, for the Dreamcast's programs and curl
it is unpacked in PSRAM with the ROM's inflate. ESP-IDF's IPv6, company Wi-Fi, certificate requests, revocation lists
and rare curves are off (about 40 KB). Kept: the TLS error texts (the VPN's log lines use them) and PEM writing (the
page's own https certificate). Not tried on hardware yet: the page, its https, the VPN, Google Drive and WebDAV are
what to look at.

### 2026-12-23: smoke test before the hardware run

* **The virtual SD card could not have kept a VMU image on the box.** With an image written it holds about 340 KB of
  PSRAM (its tables, the blocks, the path table), and a commit took 216 KB more: about 570 KB, with some 520 KB free
  (550 before the VPN profiles were unpacked into PSRAM the same day). The PC tests never ran out of memory. Now: the
  traffic log's ring is 512 KB (was 768), a commit takes only as much as the biggest changed file, and
  tests/test_vcard.c has a ceiling and a commit without memory.
* A save the store refused (flash full, the Dreamcast online) counted as done and was tried again only after the next
  write. Now it stays unsaved, is tried again every 15 s, and the log says so.
* The PSRAM lows in sessions 5-7 (7-12 KB) were there before each test session began: most likely the Trident
  update, which takes 512 KB for its image (not proven).
* dccheck's SD step wrote 256 KB to the card's root: the virtual card holds 176 KB and keeps only openMenu's folder,
  so the step would have failed with nothing wrong. There it writes 128 KB in OPENMENU, and reads it again after 8 s,
  when it comes from flash. Its report is not saved on the virtual card.
* Not changed: KallistiOS repeats a failed SD read once without a word ("0 failed reads" is not "clean"), and a read
  that meets a commit waits longer than KallistiOS does; the log says how long each commit took.

### 2026-12-24: the session log, read through before the hardware run

Sessions 1-7 (0.5.0.9-0.5.0.19) against the code. In session 7 (144 KB in 8 min): dccheck's reports
22 %, a line per packet 20 % (half of them dccheck's own HTTP), W5500 frame traces 18 %, counters 12 %,
15 % of everything exact repeats. Changed (ESP32 only):
* Cloud faults were only on the page: cloudsave.c says them now (say_state), and what was copied; the
  virtual card says why it does not start.
* The session file starts with a summary and has the storage's state (flash, cloud, virtual card, saves).
* An automatic test cleared the start's lines, the reason of the last restart with them: they are kept
  (the first 30 s, 6 KB) and put at the top of the new session.
* The copy in flash: a clear asked for during a session waited until the session was over, so nothing of
  an automatic test was in flash until then; and with one erase per 30 s it took ~140 B/s where session 7
  wrote ~300 B/s. Now sectors are erased ahead between sessions, and such a clear needs no erase. Found by
  reading and in the host test, not seen on the hardware.
Later: fewer frame traces and packet lines, "frames to Pi" when they go to the ESP32 (Trident's code), the
time of day, the cut "PPP is up" line.

### 2026-12-25: a second look before the hardware run (everything since 0.5.0.19, read line by line)

Found by reading and in host tests; none of it has been seen on the hardware.
* While Poseidon wrote a save to flash it did not answer the Dreamcast: 0.13-0.3 s for a changed VMU image, 1-2 s
  for a new one (18-36 sector erases). KallistiOS gives a read less than 0.1 s and a write 0.5 s, tries once more and
  gives up. openMenu ignores an error of LASTDISC.TXT, which it writes as it starts a game: without that file the game's
  saves are not backed up afterwards. Now a commit can be interrupted: the store calls back after every erase, the
  card's task answers there (at most ~60 ms of flash work in between in tests/test_vcard_live.c), and when the
  Dreamcast wrote meanwhile the commit's last step waits for the next one.
* The card under a mounted file system could change: slot card <-> virtual card, or the virtual card laid out anew
  after a restart of Poseidon. KallistiOS restarts the card after an error and goes on with the old FAT: it would have
  written over the files of a real card put into the slot. sdsource_model.h: another card only after a new start of the
  card by a program, a refused one, or the Dreamcast off; the virtual card has an id for that ('V').
* dccheck's `sd files` on the virtual card never got as far as the flash: every step of a run posts over the W5500
  first, which counted as "online" for 30 s. The card's files are now written 5 s after the last packet, and dccheck
  waits 15 s.
* An empty file in openMenu's folder was "a save not kept", tried again every 15 s for ever, and kept the cloud's
  images off the card.
* A block that could not be read from flash was given as zeros; it is an error now.
* The same VMU image again made a new version each time: five games without a save pushed the older versions out.
* With more than 399 files and folders on the virtual card, those beyond were taken for deleted.
* Large collections: a commit and the card's start searched the list for every file (quadratic and worse).
* An automatic test the Dreamcast did not finish stayed "running" until the box restarted.

### 2026-12-31: DCNet for W5500 and Broadband Adapter programs

DCNet only took calls (modem, serial); Ethernet programs always used the box's own network. Now they follow the
same switch. The way is Flycast's (its emulated Broadband Adapter): TCP to the access point's port 7655, first the
"frame" `DCNET\1`, then every Ethernet frame with its length in two bytes, little-endian. DCNet's DHCP, gateway and DNS
serve the Dreamcast; nothing of DreamPi's rules, the VPN, UPnP or DCNow! applies (as with a DCNet call).
* Which network a program gets is decided at its DHCP DISCOVER (dcneteth_model.h), as a call decides when it dials: a
  running game keeps its network. A fixed address means nothing on DCNet, so such a program stays on the box's network
  and the page says it.
* The box stays in reach: frames for its MAC or for 192.168.98.1 go to lwIP, which knows the Dreamcast's DCNet address
  the way it knows a fixed address of another network (dcfix.c). openMenu always asks 192.168.98.1.
* One task (dcnet.c's) connects and reads, for calls and Ethernet alike; a small one with its stack in PSRAM sends, so
  the link's and the W5500 driver's tasks never wait for the Internet. A call ends the Ethernet connection.
* ESP-IDF's W5500 driver has no lock around sending a frame: lwIP's thread and DCNet's task share one in wired.c.
* **DCNet over the serial cable had no pacing.** The access point's bytes went to the cable as fast as they came: with
  its 4 KB full it refuses packets, and that stops the whole link, the Dreamcast's own bytes too (what made Quake III
  lag on 19 Nov). Now in pieces of 256 bytes with serq_model.h's estimate. An endless stream shows every error of that
  estimate: the cable's bytes are 10.125 bits long (stop bit 9/8), 1.25 % more than the model counts; it counts with 97 %
  of the rate here.
* Broadband Adapter games now count as a session everywhere the others do (flash writes and Wi-Fi scans wait, first
  frames in the log, the traffic log ends its session).
* dccheck finds the box at 192.168.98.1 when DCNet gave the address; its plan has `dcnet w5500|bba|serial`: 90 s of
  DCNet without changing the setting (`dcnettry` in /api/net).
Not on hardware. Not known: whether DCNet wants different MAC addresses from all its players (W5500 patches may use
one MAC for every copy of a game), and what a program sees when the access point ends the connection and the box
connects again.
