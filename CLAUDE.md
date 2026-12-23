# DC-PicoLink: notes for working on this repo

Read docs/ARCHITECTURE.md first (goal and design), docs/ROADMAP.md (what's next),
docs/DEVLOG.md (how the hard bugs were found; read before touching timing code).

Cross-repo plan, vocabulary, decisions and licenses of the DC- family: `docs/unified/README.md` (read `03-decisions.md` before changing anything that talks to another repo).

## Build and test
- Pico SDK 2.1.1 + Ubuntu `gcc-arm-none-eabi`. `cmake -S firmware -B build -DPICO_BOARD=pico -DDC_SYS_KHZ=250000 [-DDC_DIAG=0|1] && make -C build`
- `tools/run-tests.sh [build-dir]`: C model tests; with a build dir also the PIO simulations (both pin layouts); with IDF_PATH set also the SD-over-link test with ESP-IDF's FatFs.
- Board layouts: `-DDC_BOARD=pico` (default) or `zero-stack` (DC on GPIO9-14, ESP32 link over SPI). ESP32: `sdkconfig.zero-stack` for the SPI link.
- `tools/make-dreampi-setup.sh`: the one-file DreamPi installer (never commit the generated file).
- CI (.github/workflows/build.yml) publishes two firmware files, `dc-picolink-<ver>-rp2040.uf2` (Zero or Pico, the stack's pins, diag on) and `dc-picolink-<ver>-esp32.bin` (merged; the page takes it too), plus the DreamPi installer; other builds and ELFs go to the `more-*` artifacts. Tags `v*` make a GitHub release of the three.
- The firmware's first status line carries the version (`tools/version.sh`: 0.FEATURE.FIX.BUILD-commit, FEATURE.FIX in `VERSION`); always check it in a user's log before analysing.
- Versions: raise `VERSION` by hand (FEATURE for a milestone or large change, FIX for a smaller one, BUILD restarts at 0); merge PRs with squash so BUILD goes up by one per merge.

## Rules learned the hard way
- core1's W5500 header path (`w5_header`, `w5_frames` in spi_slave.c) is timing-critical: after a change, compare its disassembly with the previous build and run pio_sim. Diagnostics must never run before the answer.
- SEND/RECV written to Sn_CR run after the next frame's answer (w5_pend in spi_slave.c): KallistiOS reads Sn_CR back ~0.6 us later and a command run in that gap made the read late. Any frame other than Sn_CR, and the bookkeeping, runs a pending command first; tests/test_w5500_defer.c must pass.
- The cable follows the Dreamcast's serial rate up to 1562500 (AB_MAX_RATE, baud_model.h; it stopped at 400000 before 0.5.0.10); tests/test_serial_sim.c walks dccheck's ladder to 1562500 and back and runs PPP there.
- A link packet the cable refuses holds the whole link, both ways. A full emulated W5500 receive buffer is waited on for at most 5 ms (20 ms let 246 drops hold the link ~5 s in one run), then the frame is dropped (as a real W5500 does), and the frames after it are dropped at once until one fits again (the 5 ms only at the start of an overflow); waiting per frame let the cable's own packets to the ESP32 stall until the ESP32 took the link for down.
- Deadlines on time_us_32 use deadline_model.h (dl_set/dl_ahead, time since set, unsigned): a stale `(int32_t)(now - until) < 0` is true again for 35.8 min in every 71.6, and a deadline is often first looked at long after it was set (the auto-baud hold-off, set at power-up, blocked every speed change in dccheck runs 36-72 min after power-up). The box (on its own supply) and the cable may stay on for weeks: time compared as time since an event (unsigned), never as `until` signed, and the sims run with the cable just powered up and hours in (test_serial_sim's ladder at 2 s, 53 min, 18 h).
- KOS samples RXD right after raising the clock: MISO changes right after the rising edge, and GPIO4 stays at the default pad (slow slew, 4 mA). Fast slew/8 mA broke cable→DC data (DEVLOG, net7).
- SD detection: only while the W5500 socket is closed (`sd_locked` while it is open; openMenu closes it around SD access); ≥ 2 leading 0xFF; armed only after the SD shifter realign.
- W5500 RECV with a bad RX_RD resyncs to rx_wr (drop buffered frames); never put back a position that may be inside a frame.
- Baud above 115200 = dcload's divider exactly (baud_model.h), including the 8-bit wrap above 1562500.
- Dreamcast pins: always via PIN_* / DC_PIN_BASE, never literal GPIO numbers; the PIO programs keep absolute `wait gpio` and are moved at load (dc_pio_reloc.h).
- SPI link: the cable never clocks unless HS is high AND HS has fallen since its last transaction (edge latch); any change to that rule must pass tests/test_link_spi.c (it caught a probe that beat the ESP32's post_trans).
- Host side for DreamPi stays an add-on: own files, services, iptables chains; never edit DreamPi's scripts.
- The slot card has one writer: the ESP32 reads between the Dreamcast's requests (the Dreamcast first), and writes only while it holds the card; the Dreamcast's requests wait meanwhile (sdlink_model.h). Never let both write the FAT; read it again after the other side wrote.
- The debug build (DC_DIAG=1) runs from RAM and is near full: big buffers are allocated at start (see the capture ring), not static with alignment. .bss starts on a 16 KiB boundary (rx_ring): code past it costs 16 KiB at once (`arm-none-eabi-objdump -h`: .data must end below the .bss start); the slot card's code is built -Os there.
- The serial line to the Dreamcast keeps whole packets on the ESP32 (serq_model.h); never wait inside lwIP's thread for link room. tests/test_serq_sim.c must pass.
- Cable update over the link (fwup_model.h): LINK_CH_FW only to a cable whose hello.caps has fwup; the image stays in the upper MiB until its CRC checks out; the copy over the program runs from RAM with core1 reset and interrupts off (the build is copy_to_ram: keep it so).
- Traffic log (tracelog_model.h / esp32 tracelog.c): its hooks take a spinlock for short copies only, never wait; SD saves go through sdfs_save (the card's one-writer rule) and only in a 5 s pause of the Dreamcast's SD use; a Dreamcast program must mount the FAT again after such a pause (dccheck does).

- The Dreamcast's ways to the network share one address plan: TCP to it passes only to ports it sent from in this session (ipfilter_model.h tcp_ports, cleared by dcside_new_session on a call, a DHCP request or another interface), so an older program's answers never reach the next one.
- PPP to the Dreamcast: frame headers go out raw (7E FF 03), as DreamPi 2.1's patched ppp_async; lwIP escapes the 03 during LCP, out_cb rewrites it (pppout_model.h, tests/test_pppout.c).
- DNS: KallistiOS asks every 500 ms from port 1024 and takes any answer; the box answers each question once (dns_model.h dns_once) or the extra answer lands in the next query.
- Web handlers register through web_reg (web.c): IDF's server ignores "Connection: close", and the Dreamcast's HTTP/1.0 programs read until the box closes (httpclose_model.h); a request on the web_async worker is closed by the worker, never under it.
- Anything that routes to the Dreamcast's interface checks it is up (dclan_route, ppp_output_to_dc): the PPP netif stays in dclan's in_nif after a call ends, and a home packet sent into the freed call crashed 0.5.0.7.
- PPP server is silent (lwIP waits for the Dreamcast's LCP request, retries after 3 s as pppd): a request sent with CONNECT was lost and the call waited 6 s.
- esp_http_client returns ESP_OK for a body cut short: compare with Content-Length.
- The web server has one task: anything slow for the Dreamcast (the page over serial, dccheck.bin) goes through web_async (web.c's worker), or the phone's page loses the box.
- Port numbers of the box's own servers: http 80/32768, DCNow! 1998/32769, https 443/32770 (ctrl ports must differ or httpd_start fails with ESP_FAIL), dccheck's line test and speed tests UDP 32771 (burst.c: DCBURST, DCSPEED, DCUP; answers only the Dreamcast's addresses; paced on esp_timer, never on the 10 ms tick), the box's uplink speed /api/speedtest (speedtest.c).
- dccheck's automatic test run reads tools/dccheck/testplan.txt (via CI's ci-binaries and the box's /api/testplan): put the steps a change needs there, so the owner can run them hands-free; keep steps that need a person (sd shared) out of it.
- dccheck judges the link with what games depend on: UDP/ICMP through the line (udp.burst). KallistiOS's TCP is no game's stack (its FIN handling acks out of order): tcp.* results there are information unless the request itself fails.

- Session log in flash (sesslog_model.h, main.c): partition subtype 0x40 (found by subtype, the label differs on older boxes); during `dc_session_busy()` at most 1 KB of writes a second and one sector erase every 30 s; "New session" erases only outside a session. tests/test_sesslog.c (power cuts) must pass.
- Save backups (cloudsave.c, in testing): never before the main code; no flash write or sync while `dc_session_busy()`; the store's flash is 0x320000-0x3FFFFF (partition vmusave, registered at run time when the table is older); OAuth client IDs/secrets are the user's, never committed.

- ESP32 memory plan (sdkconfig.defaults, DEVLOG 2026-12-13): PSRAM is required; internal RAM only for DMA, interrupt data and the stacks of tasks that touch the flash (NVS, OTA, partitions: ESP-IDF asserts). Every other task starts with task_ext (stack in PSRAM; task_ext_end to end itself); a task_ext task must never reach a flash call or open a TCP connection (lwIP asserts in tcp_isn: 0.5.0.6 crashed at start), directly or through another module; every TCP connect calls tcp_ok_here first. main/'s static variables are in PSRAM (linker.lf) except link.c, main.c, leds.c and the USB files: a variable an interrupt touches goes in one of those. Big buffers: ext_alloc (PSRAM or NULL, never internal); nothing big is held whole (dccheck streams). USB transfers are allocated only while their device is plugged in (usbeth.c). Check the memory report (90 s after start) after a change.
- Virtual SD card (vcard_model.h, vcardlink_model.h, vcard.c): the layout must not change while a program has the card mounted (KallistiOS sends CMD0 after a failed read too: only a CMD0 with no SD use before it is a new start); after a change run tests/test_vcard.c, test_vcardlink.c and `firmware/tests/kosfat/run.sh <KallistiOS source>` (KallistiOS's driver behaves differently from FatFs). A slot card and the Pi come first. No flash write while `dc_session_busy()`.
- Serial VMU images in the cloud (svmucloud_model.h, tests/test_svmucloud.c): only SLOT1-5.VMU go there, never LASTDISC.TXT (it says what THIS console started) or the settings; a slot in play takes nothing from the cloud; of two different results both are kept; state.txt is written last. A file that comes from the cloud is shown on the card only at the Dreamcast's next start of it (vc_add before vc_fresh).
- The page's string in web.c is not compiled: tools/page_gz.py reads it and the build puts it in gzipped, as the VPN profiles (gz.c unpacks them for a client without gzip: the Dreamcast's programs). tools/check-web-page.sh compares it with what a C compiler makes of it.
- IPv6, company Wi-Fi and rare elliptic curves are switched off in sdkconfig.defaults for space (3 % -> 9 % free, 2026-12-23): use IPv4 structures only.
- The home diagram (wayDraw in web.c): details are off by default (localStorage dcpl.det), faults always show; every part leads to its settings (goTo: found by the card's title, so a renamed card needs a change there). The game that runs comes from openMenu's LASTDISC.TXT (playing_model.h).
- The page calls the two boards **Trident** (the RP2040 in the Dreamcast's serial port: coder's cable, W5500 and SD card in one) and **Poseidon** (the ESP32); the owner's choice "for now" (2026-12-23), set once as N_PICO/N_ESP in web.c. Code, logs, file names and the API keep cable/box/esp32. Not "Neptune": Sega's cancelled console and the GF1 Neptune have that name.
- The page: DC99's three typefaces (the owner wants them: Unbounded titles, Source Serif text, JetBrains Mono buttons, states and small print) in few sizes (14/16/13/12), buttons in a row equally wide (.act), switches at the right (.ck), a status on one line with its details behind a tap, rarely used debug cards folded (.cl).

## Conventions
- Status lines are plain English, read by users in `journalctl`; keep them short and specific.
- Models (`*_model.h`) stay host-compilable and get a test in firmware/tests for every fix.
