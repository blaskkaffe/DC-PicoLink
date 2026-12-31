# Hardware test checklist (zero-stack: RP2040-Zero + ESP32-S3 SuperMini)

Firmware: the cable `dc-picolink-<version>-rp2040.uf2` (Zero or Pico), the ESP32
`dc-picolink-<version>-esp32.bin` (USB modem port) or, from the `more-esp32` artifact, `-esp32-nomodem`
(USB socket stays the ESP32's console). Everything is read on the page (`http://192.168.4.1`
on the setup network, or the box's home-network address). Send the status lines of anything
that fails.

Before hardware: `IDF_PATH=... tools/run-tests.sh <zero-build>` also runs two end-to-end
simulations. `test_serial_sim` is the serial line bit by bit (the Dreamcast's SCIF at 111607 or
120192, the cable's PIO receiver and auto-baud, the ESP32's Hayes stub and PPP framing, and back):
openMenu's "AT" probe, a loader then a game after an SD session, a Quake III-like PPP load.
`esp32/tests/run-dcside-test.sh` is the ESP32's Dreamcast network on ESP-IDF's own lwIP, NAPT and
DHCP server between a KOS-like Dreamcast and a home router: DHCP (both broadcast flags), DNS,
a master-server query, hang up and reconnect, twelve Quake III starts with new MACs, a fixed
address (`-v` prints every frame).

## 0. The stack itself

- [ ] Power from the ESP32's USB only (Zero fed through the 5V pin, no USB on the Zero): page
      shows `link: up`. If not: is the Zero's LED on? What does the CABLE box say?
- [ ] Power from the Zero's USB only: `link: up`.
- [ ] Power from the Dreamcast's serial port only (once wired): `link: up`.
- [ ] `esp32 link self-test: PASS, 2000 packets ... KB/s` after each power-up.
- [ ] `heap` in `/api/status`: free > 40 KB, min > 10 KB after an hour with a call.
- [ ] Log stays readable: no line repeating every few seconds while nothing happens.
- [ ] Home tab (2026-12-17): "Internet for the Dreamcast" is one row per part (Serial, W5500 cable,
      USB modem if built, VPN, DCNow!, DCNet, Netlink, DNS, Home network, Port forwarding): the
      state coloured (green on, yellow waiting, grey off, red fault), the numbers in small text under
      it; readable on a phone, nothing lost compared to before. The *69 tick box is gone; the
      DCNow!/DCNet switch alone decides; a box that had the old *69 mode starts as DCNow!.
- [ ] Privacy (on by default): the session log's download and the *Copy* button hide the Wi-Fi name
      (`<home wifi>`), the public IP (`<public ip>`), the DCNow! ID (`<dcnow id>`), the setup network's
      suffix (`xxxx`) and MAC addresses (first half kept, `xx:xx:xx`); a name split across a download
      chunk is hidden too (download a long session). The tick box under *Copy* turns it off and it
      sticks after a restart.

## Automatic test run (hands-free; dccheck from the newest test build)

Arm it with *Automatic test run* on the page, start dccheck: 10 s countdown, then the plan
(`tools/dccheck/testplan.txt`, or a plan pasted on the page). Words after a step run only those
checks, so what already passed need not run again until a big change. The 2026-12-17 plan:

- [ ] `serial ser.at fast`: the auto-baud at every rate after a long uptime (no hold-off block),
      the call at 1562500 (the Dreamcast-side loss, about 15% before, is still open).
- [ ] `w5500 udp.burst speed kos.drops ping`: the W5500's 3-8% loss at 25-600 KB/s. `kos.drops`
      says whether KallistiOS drops packets itself (bad UDP checksum / bad size): if it counts the
      missing ones, the bytes are damaged on the cable's MISO line (timing), not lost.
- [ ] `speed w5500`, `w5500`: the speed menu to the maximum and the full W5500 set; the line test
      no longer overflows its stack.
- [ ] `speed serial`, then `modem udp.burst speed kos.drops`: `box.uplink` over the modem
      (was `HTTP 0`).
- [ ] `sd read`, `switch 2`.
- [ ] Not in the plan: `sd files` (after it the W5500 hung at DHCP in both runs: run it by hand and send the log).
- [ ] The full link with a full W5500 receive buffer: the log says `dropped after 5 ms full`, the
      link is not held for seconds.
- [ ] Results page and session log redacted as above before sharing.

## 1. Internet side: Wi-Fi and Ethernet (ESP32)

- [ ] Setup network `DC-PicoLink-XXXX` appears; page loads.
- [ ] Save home Wi-Fi: `Wi-Fi: connected to ..., address ...`; survives a restart.
- [ ] `DNS: N overrides and M extra servers from dreamcast.online` (or a reason it failed).
- [ ] Router intercepting DNS: `DNS: your router answers DNS questions itself ...; asking ... over TCP`.
- [ ] `public address a.b.c.d` line, or the "IPv4 is shared by your provider" line.
- [ ] VPN: `up to <server> for N s, tunnel address ..., N ms to the gateway`; `VPN: switched on
      by itself` if the IPv4 is shared; switching it off on the page sticks after a restart.
- [ ] Netlink: `N game server dial codes from netlink_config.ini`.
- [ ] `home network: the Dreamcast gets 192.168.x.98, this box is .99 ...` once Wi-Fi is up (as a DreamPi picks them).
- [ ] Port forwarding line: `router ... forwards 216 game ports to the Dreamcast's address 192.168.x.98` (public IPv4) or the shared-IPv4 text. The router's UPnP list shows .98, no Netlink ports, nothing for this box.
- [ ] If the router refuses mappings for another device's address (UPnP "secure mode"), the line says `refused`; DreamPi has the same limit.
- [ ] `http://dreampi.local:1998` shows `mac_address` / `is_enabled`; dreamcast.online/now/configure
      finds the box and the name can be set.
- [ ] Wired uplink (W5500 module on the ESP32, cable to the router): wired line shows `uplink`
      with a DHCP address; Internet still works with Wi-Fi switched off.
- [ ] The same with a USB Ethernet adapter (Realtek RTL8152/8153 or any CDC-ECM; never tried on hardware yet) on the ESP32's USB socket:
      `USB: Ethernet adapter ... (CDC-ECM) set up`, then `wired port (USB): uplink, address ...`.

## 2. Serial cable (Dreamcast serial port -> Zero -> ESP32 modem emulation)

- [ ] Dreamcast on: CABLE box `link.mode serial`.
- [ ] A game or browser set to "modem" dials: `Dreamcast dialled <number>; starting PPP`,
      `PPP is up: Dreamcast 192.168.x.98, DNS and gateway 192.168.x.99` (or the tun+1 address with the VPN up), then
      `home network: the Dreamcast is 192.168.x.98 there; this box answers for it (proxy ARP), no NAT`.
- [ ] The router's device list shows .98 (with this box's MAC); from a computer at home, `ping 192.168.x.98` answers while the Dreamcast is online (if the game answers pings).
- [ ] Web browser loads pages; DNS line counts questions.
- [ ] During a big download over serial, `queue_full` in `/api/status` (ppp) may count up, but other traffic (the page, the VPN, a second game) keeps answering at normal speed.
- [ ] Serial queue: Quake III's lagometer and ping with and without a download in a web browser
      at the same time are close (before: the ping jumped by up to a second). A game alone: as before.
- [ ] VPN auto: the log has `VPN: ping <server> N ms, ...` and connects to the first one listed;
      with ICMP blocked to all of them, `no answer` everywhere and shumania is used.
- [ ] Phantasy Star Online connects; Quake III master list loads.
- [ ] DCNow!: the box shows up as online while the game is connected.
- [ ] DCNow! ID on a new box (before any Wi-Fi was saved): typing a MAC works; after the first
      Wi-Fi connection the field is gone, and typing through `/api/net` is refused with a status line.
- [ ] *Clone DreamPi* with a real DreamPi on the network (empty address, then its address):
      `cloned the DreamPi at ...`; *DCNow! ID* switches between this box and the clone; with this
      box's own `dreampi.local` answering only, the clone says `only this box answered`.
- [ ] Mode *only while it is away*: with the cloned DreamPi on, the box reports with its own ID
      (`reporting with this box's own ID`); power the DreamPi off: after ~90 s and no running
      session `reporting as ... (the other device's ID)`; power it on: back to the own ID.
- [ ] Peer-to-peer game (ChuChu Rocket!, Planet Ring): with the VPN on a shared IPv4.
- [ ] DCNet: select DCNet on the page, ISP password `password`, dial: `DCNet: connected to <AP>`.
      Then a longer download (a web page with pictures): the Dreamcast's own packets go on meanwhile.
- [ ] Hang up and dial again (no restart needed).
- [ ] Fast serial (dcload-serial 1.5 Mbaud from a computer on the Zero's USB).
- [ ] No Dreamcast, computer on the Zero's USB: `screen` the port, `AT` -> `OK` from the ESP32.

## 3. W5500 emulation and SD card on the Dreamcast's serial port (Zero)

- [ ] A W5500-capable program (KOS/dcload-ip build for the serial-port W5500): `mode: ... SPI`,
      DHCP lease (cable network line: `DHCP leases 1 (192.168.98.x)`), pings / page loads.
- [ ] Long transfer: no `spi: ... short/aborted frames` error line appears.
- [ ] DCNow! session starts with Ethernet traffic.
- [ ] DCNet: select DCNet on the page, start openMenu or a W5500 game with DHCP: `DCNet: connected to <AP> port
      7655 (W5500)`, `DCNet: the Dreamcast got <address>`; the game's lobby shows DCNet's players; openMenu still
      sees the box (its network switch works). dccheck's plan has this as `dcnet w5500` and `dcnet serial`.
- [ ] The same with a Broadband Adapter in the wired port (`(Broadband Adapter)` in the lines): Quake III, PSO.
- [ ] Switch to DCNow! during a DCNet game: the game goes on; the next start of a game is on DCNow!.
- [ ] A game with a fixed address while DCNet is chosen: it is online through DCNow!, the page says why.
- [ ] SD card in the slot at power-up: `SD card: N MB SDHC/SDXC in the slot`.
- [ ] A loader (openMenu, DreamShell) lists the card; a game loads from it.
- [ ] Page *SD card*: with openMenu running, *Take the card* is refused while it reads the card,
      works 3 s after; folders open; download a VMU save; upload a file and download it again
      (same bytes); make and delete a folder; *Give it back*; reset: openMenu sees the new file.
- [ ] Close the page while the card is taken: after ~60 s `SD card: back to the Dreamcast`.
- [ ] Pull the card while the page has it: the page reports it, the cable logs the card gone.
- [ ] Writing (a save, a file copy) and reading it back after a restart.
- [ ] Card pulled: `SD card: removed or not answering`; put back: found again within ~2 s.
- [ ] No card: one line `SD card slot: no card (no answer)`, nothing repeating.

## 4. USB modem (Dreamcast modem -> phone cord -> USB voice modem on the ESP32)

- [ ] Modem plugged in: `USB modem vvvv:pppp plugged in`, `dial tone on`.
- [ ] Per modem model (not only the first one): the line `USB modem ... says it is: ...`, and
      `voice mode set with AT+VSM=...` (first call); note modems that fail with their log lines.
- [ ] A USB device that is no modem (a stick, a keyboard): one line, no repeating, the port stays usable.
- [ ] Dreamcast dials: `the Dreamcast dialled <number>; answering in 8 s`, `CONNECT 115200` (the port speed, as DreamPi), PPP up.
- [ ] Browser, PSO, Quake III master list; DCNow! online.
- [ ] DCNet (selected on the page): dial: `DCNet: connected`.
- [ ] Hang up on the Dreamcast: `the line dropped` / `ended the call`, dial tone back.
- [ ] Modem unplugged mid-call: `unplugged during the call`; plugged back: dial tone again.
- [ ] Netlink game server code (e.g. Sega Rally 2 `0352002700`): `<name>: connected to ...`.
- [ ] Netlink direct dial between two boxes (or a box and a DreamPi): `#a*b*c*d#` on one,
      `0`/`00` (waiting) on the other: `Netlink: connection established`, ping line.
- [ ] Netlink matchmaking: `#0xx#` waiting / `#xxx#` calling: `matched with ...`.
- [ ] XBAND server number from a Genesis/SNES XBAND (if you have one): `XBAND: connected to the server`.
- [ ] Capcom matching number `0642542154` (Japanese Capcom games): PPP up.

## 5. BBA over a wired port (real Broadband Adapter -> Ethernet -> W5500 module or USB Ethernet adapter)

Run it once on each port, then with both: the BBA on one port, the router on the other
(`wired port (W5500)` and `wired port (USB)` lines, each with its role).

- [ ] Cable from the Dreamcast's BBA: after ~10 s the wired line shows `BBA`, DHCP lease
      `192.168.98.x` to the Dreamcast.
- [ ] BBA games (PSO, Quake III, browser with BBA): Internet through Wi-Fi.
- [ ] DCNow! session with BBA traffic.
- [ ] `home network: the Dreamcast (192.168.98.x here) is 192.168.x.98 at home` while the BBA is in use; the router's UPnP list still points at .98.
- [ ] Swap the cable to the router: the role changes to `uplink` without a restart.

## ESP32 USB socket (modem build)

- [ ] Cable over USB: a Zero (or Pico) with the new firmware into the ESP32's USB-C: ESP32
      `USB: DC-PicoLink cable plugged in; the link runs over USB`, cable `esp32 link: over USB`,
      `link to the cable: up`, the link self-test PASS; a serial game connects as over SPI.
- [ ] The same through a USB hub.
- [ ] A cable with older firmware: `USB: a DC-PicoLink cable without the link interface ...`.
- [ ] The USB modem still answers a call (plugged in alone, then through the hub).
- [ ] DreamPi with the new cable firmware: dcsd still finds the SD interface (not the link one).
