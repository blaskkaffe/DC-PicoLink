# Architecture

## Goal

A universal Dreamcast-to-computer adapter on the Dreamcast's serial port, usable in
some way from any host platform. It replaces a separate coder's cable, a W5500 adapter
and a serial SD card adapter, and works together with DreamPi or without it.

## The three functions

**Coder's cable.** A Dreamcast UART tuned for Dreamcast traffic: exact Dreamcast baud
rates (the same divider arithmetic dcload uses, so no mismatch up to 1562500), auto-baud
that follows the rate the Dreamcast really sends, FTDI-style 3x sampling, hardware flow
control. Covers dc-tool-ser/dcload-serial, the KOS console, and serial PPP (Netlink or
any PPP server on the host).

**W5500.** The Dreamcast sees a WIZnet W5500 on SCIF-SPI (socket 0, MACRAW). The host
sees a standard USB network interface (CDC-NCM) carrying the Ethernet frames, which it
routes or bridges to its own network like any USB Ethernet adapter.

**SD card.** The Dreamcast sees an SDHC card in SPI mode. Any SCIF-SPI SD program can
use it; openMenu 1.7.1 is the main user (default settings, per-game folders with a VMU
backup that is copied to the controller's VMU at launch and back afterwards).
* Today: blocks come from a disk image on the host (`dcsd` daemon, USB vendor interface).
* Written (not on hardware yet): a physical SD slot on the board's own SPI pins, with the
  RP2040 emulating the card protocol towards the Dreamcast and using the card as storage
  (`sdcard_model.h`: multi-block streams, every block's CRC checked). No host software
  needed; the card can be read in any PC.
* Written (not on hardware yet): with the ESP32, the slot card's files on the web page. The
  cable lends the card block by block over the link (`sdlink_model.h`), FatFs runs on the ESP32;
  shared with the Dreamcast first: the page reads between its requests, and writes only while it
  holds the card (the Dreamcast's requests wait meanwhile).
* Planned: the board shows the card as a USB drive while the Dreamcast is off.

## Mode selection

The Dreamcast uses the same four signals (TXD, RXD, RTS, CTS) either as a UART or as an
SPI bus (CTS = clock, TXD = MOSI, RXD = MISO, RTS = chip select). Only one is possible
at a time.

* **Serial or SPI:** GPIO6 drives the Dreamcast's CTS through 1 kΩ and GPIO2 reads it
  back. When the Dreamcast turns CTS into its SPI clock, GPIO2 stops following GPIO6
  (16 clock edges within 1 ms → SPI). When the line is released for ~200 ms → serial.
* **SD or W5500 within SPI:** both share one chip select, which no real hardware
  combination does; only the emulation makes it possible, so the rule is simple:
  * SD is recognised (a frame starting with ≥ 2 × 0xFF and a command with a valid CRC7)
    while the W5500 socket is closed. While it is open the session is network only.
    A program that wants both (the openMenu fork) closes the socket around its SD
    access and opens it again afterwards; games keep it open, so they never see SD.
  * A manual override (`dcsd-mode sd|w5500|spi|serial|auto`) forces a mode.

Every Dreamcast-facing pin stays high-impedance until the Dreamcast is up (some
consoles hang on boot otherwise). "Up" is the Dreamcast driving TXD/RTS high, or, with
the optional sense wire, its 3.3 V supply (found automatically).

## Firmware

RP2040, Pico SDK, runs from RAM (no flash-cache stalls), 250 MHz recommended.

* **core0:** TinyUSB (composite device: CDC-ACM serial, vendor interface, CDC-NCM), the
  UART bridge with DMA, auto-baud, the SD card's host link (USB vendor interface to `dcsd`, or
  the card in the board's own SPI1 slot), the ESP32 link (UART, or SPI on the zero-stack), the
  link self-test, status lines.
* **core1:** the bus watcher and everything timing-critical. In SPI mode it runs with
  interrupts off: a W5500 read must be answered within ~250 ns of the header, and KOS
  bit-bangs SPI with clock-low phases of ~40 ns.
* **PIO:** pio0: UART TX/RX, a baud meter, the SD shifter. pio1: the W5500 shifter (finds
  frame ends itself; MISO changes right after each rising edge, because KOS samples RXD
  late), and a logic-analyzer capture for diagnostics.
* Host-testable models (`firmware/*_model.h`, tests in `firmware/tests`): for the cable itself
  `w5500_model.h`, `sd_model.h`, `sdcard_model.h`, `sense_model.h`, `baud_model.h`,
  `link_model.h`, `link_spi_model.h`, `link_test_model.h`, `sdlink_model.h`, `serq_model.h`; the rules
  shared with the ESP32 (it compiles the same headers) `hayes_model.h`, `hdlc_model.h`,
  `ipfilter_model.h`, `dns_model.h`, `dcnow_model.h`, `pubip_model.h`, `vpnpick_model.h`,
  `usbmodem_model.h`, `dcnet_model.h`, `netlink_model.h`, `dclan_model.h`. List with one line each: [REFERENCE.md](REFERENCE.md#host-tests).
* Builds: release (diagnostics off) and debug (`DC_DIAG=1`: PPP frame checker, logic
  capture, per-frame lists, late-read detail).

## Host side

| Host | Serial | W5500 network | SD card |
|---|---|---|---|
| DreamPi (Raspberry Pi) | `/dev/dccable`, Netlink | `dcusb0`: DHCP, NAT, Dreamcast Live VPN address (`dcusb0-vpn`) | `dcsd` (until the SD slot) |
| Linux PC | works (CDC-ACM) | planned: NetworkManager/systemd-networkd sharing | — (SD slot) |
| macOS | works | planned: Internet Sharing | — (SD slot) |
| Windows | works | planned: built-in NCM driver (Windows 11) + Internet Connection Sharing | — (SD slot) |
| Android | possible | possible (USB tethering stack) | — |
| **ESP32-S3** (no computer, `esp32/`) | over the link (UART on GPIO12-15, or SPI on the zero-stack) | over the link | the slot card's files on the web page |
| iOS | no USB serial / network access for apps | — | — |

**ESP32 link.** Instead of (or beside) USB, the cable can talk to an ESP32-S3 over UART0
(GPIO12 TX, 13 RX, 14 CTS, 15 RTS; 3 Mbaud, RTS/CTS), so a Dreamcast goes online without a
Pi. One framing for every kind of traffic (`link_model.h`: COBS, CRC32, channels for dc1
messages, status lines, serial bytes, Ethernet frames); dc1 keys in `cable_api.h`. Polled
on core0 without DMA: a side that can't take a packet stops reading, and hardware flow
control pauses the sender, so nothing is dropped. A computer on USB wins: serial goes to
the ESP32 only while no program has the USB serial port open, network frames only while USB
is not mounted. Wiring: [hardware/ESP32.md](../hardware/ESP32.md).

DreamPi additions are kept as a separate add-on (own files, own services, own iptables
chains, no edits to DreamPi's scripts) so they can be merged into DreamPi later.

## Constraints worth knowing

* The serial-port SD adapter's two slots and this board share the same four wires. A
  real card in the adapter would see W5500 traffic on its chip select; that's why the SD
  card moves to the board's own SPI pins instead.
* The Dreamcast modem talks to the console over the G2 bus; its data only exists in
  decoded form there. Replacing a USB modem on the host therefore isn't a GPIO job: the
  internal-mod plan keeps a regular modem (see ROADMAP.md).
* USB full speed limits the network to ~1 MB/s; the Dreamcast's SCIF-SPI is slower
  than that for reads (~550 KB/s).
