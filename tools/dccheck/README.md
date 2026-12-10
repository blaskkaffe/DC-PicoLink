# dccheck: test a DC-PicoLink from the Dreamcast, no computer needed

A Dreamcast program (KallistiOS) that tests the cable and the ESP32 box by itself: the box on
the other end is the test partner. At the end it shows a **QR code** of the results, sends the
**full report to the box's web page** (card *Dreamcast test reports*, also in *Copy log*) and,
when an SD card is in the slot, saves it as `/sd/DCCHECK.TXT`.

Get `dccheck-<version>.cdi` (disc image, for an ODE / SD loader / burning) or `.elf` from the
GitHub Actions run (workflow `build`, artifact `dctest`). Start it from a disc or SD loader, not
through `dc-tool-ser` (that holds the serial port the tests need).

## Newer versions over the W5500

At start dccheck asks the box over the W5500 whether the newest test build (CI's ci-binaries,
`latest.json`'s `dccheck`) has another dccheck. If it does, **A** downloads its program through
the box (the box fetches it from GitHub over HTTPS; the Dreamcast gets plain HTTP, ~380 KB) and
starts it in place of the running one; **B** keeps the running one. Hold **B** while dccheck
starts to skip the question. So the disc image on the SD card only needs replacing when this
part itself changes. Needs box firmware with `/api/dccheck` (dcprog.c) and Internet on the box.

## A run

1. Pick the path with the controller:
   **A** serial cable, **B** W5500 over the cable, **X** the Dreamcast's modem to a USB modem on
   the box, **Y** a broadband adapter on the box's wired port.
2. The SD card checks run first when a card answers in the cable's slot.
3. Then that network path, then the network checks.
4. The QR code: scan it with the phone and paste the text into the chat, or use *Copy reports* on
   the page (has everything, also the log). To fit, the QR code cuts each value short (to 40, 24 or
   12 characters when there are many results); the page and DCCHECK.TXT on the SD card have them whole. **A** switches between the QR code and the log.

After a test, Start on the results screen shuts the network stack and the adapter down and goes
back to the test menu, so paths can be tested one after another; Start on the menu goes back to
the Dreamcast's own menu. If a path behaves differently as a later run than as the first one
after a reset, test it first after a reset to compare. The page keeps the last report of every path until the box restarts.

## What it checks

| Name | What |
|---|---|
| `isp.dreamkey` / `isp.planetweb` / `isp.sega` | every run, read only: the three copies of the dial-up settings in the Dreamcast's flash (Dreamkey/Dreampassport, PlanetWeb and the US games, SEGA's E blocks): login, whether a password is set, phone number, DNS. Games read different copies (Alien Front Online does not see Dreamkey 3.0's) |
| `isp.same` / `isp.phone` | whether the copies agree; a number shorter than 7 digits. The full report lists the blocks themselves (passwords blanked out), and the whole settings partition is saved as `DCISP.BIN` on the SD card |
| `sd.init` / `sd.read0` / `sd.readspeed` | the slot card answers; block 0 (`55AA`); 1 MB read speed |
| `sd.fat` / `sd.write` / `sd.readback` / `sd.delete` | FAT mounted read-write; 256 KB file written, read back and compared, removed |
| `sd.shared` | by hand (press **X** when asked): 60 s of the Dreamcast reading the card (4 s on, 6 s quiet) while you list, download and upload on the page; errors and the slowest read. Writes from the page go in during the quiet parts. KallistiOS caches the folder, so "root changed" may stay 0 even when the page added a file: that is the Dreamcast's view, not an error |
| `ser.at` | serial path: `AT` → `OK` from the box's modem stub at 115200, 57600, 230400 and 115200 again: the cable following the Dreamcast's rate, and how long it took |
| `ser.dial` / `ppp.connect` | `ATDT1111111` → `CONNECT`, then a PPP call |
| `modem.dial` | the Dreamcast's modem dialling the box's USB modem (fails without a USB modem on the box and a line between them) |
| `w5500.found` / `bba.found` / `dhcp` | the adapter answers; an address from the box |
| `net.addr` | the address, gateway and DNS the Dreamcast got (192.168.98.x = the Dreamcast network, which the box maps to a home address when it has one) |
| `ping.box.56/512/1400` | ICMP to the box, three sizes: answered, min/avg/max |
| `dns.first` / `dns.cached` / `dns.nxdomain` | a name that exists everywhere (dreamcast.online): first answer, the same question again (from the box's cache: much faster), a name that does not exist |
| `q3.dns` | Quake III's master name. INFO when the DNS server in use does not know it: that is up to the server's list (DreamPi, Dreamcast Live, DCNet), not the box |
| `q3.master` / `q3.servers` | the Quake III master's server list over UDP, and `getinfo` to four of the servers (times); only when `q3.dns` found the master |
| `udp.ntp` | an NTP question to pool.ntp.org |
| `tcp.box` / `tcp.internet` | the box's page over TCP twice (speed), and dreamcast.online |

Comparing the reports of the four paths shows whether every path gets the same treatment
(addresses, DNS, the master list).

## By hand, with the page

These need a person; the page shows the result as status lines (*Copy log*):

* **A serial call ends when the Dreamcast does:** after a serial run (`A`), switch the
  Dreamcast off or start a W5500 program: within ~2 s the page says `serial call over: ...`.
* **W5500 traffic and a computer on USB:** with the stack powered from a laptop, a W5500 run (`B`)
  must still get its address from the box; the page says `W5500 network: goes to the ESP32`.
* **VPN:** run a path with the VPN on and with *everything from the Dreamcast through the VPN*
  on and off: `net.addr` and the master list show the difference.

## Build

CI builds it with the KallistiOS toolchain image, next to `dctest` (`tools/dctest/ci-build.sh`).
By hand in a KOS environment: `make` (needs KOS's `libppp` and `libkosfat` addons).
`make test` (or `tools/run-tests.sh`) builds the report and QR code on the host and decodes the
QR code again when `python3` has `zxingcpp` and `opencv`. The program itself is only
syntax-checked against `stub/` (KOS's signatures); it has **not run on a Dreamcast yet**.

`qrcodegen.c/h`: Project Nayuki's QR Code generator library, MIT license (notice in the files).
