# SD card slot

The SD card sits on the RP2040's own SPI bus (SPI1), never on the Dreamcast's wires.
The same pins exist on all supported boards, so one firmware fits all of them.

New builds (the stack's pins, a Pico alone too): CLK GP26, MOSI **GP15**, MISO GP28, CS **GP14**, the
RP2040-Zero column. The other columns are the older layout (the Dreamcast on GPIO2-7).

| SD card / module pin | RP2040 (older layout) | Pro Micro RP2040 (older) | RP2040-Zero / Pico with the stack's pins | Pico (older layout) |
|---|---|---|---|---|
| CLK / SCK | GPIO26 (SPI1 SCK) | 26 (A0) | GP26 | GP26 (pin 31) |
| CMD / DI / MOSI | GPIO27 (SPI1 TX) | 27 (A1) | GP15 (SPI1 TX, zero-stack; GP27 on the Pico layout) | GP27 (pin 32) |
| DAT0 / DO / MISO | GPIO28 (SPI1 RX) | 28 (A2) | GP28 | GP28 (pin 34) |
| DAT3 / CS | GPIO9 (zero-stack: GPIO14) | 9 | GP14 (zero-stack) | GP9 |
| card detect | not used: the firmware looks for a card every 2 s | | | |
| GND | GND | | | |
| VCC | see below | | | |

Avoided: Pico GP23–25 and GP29 (on-board use), RP2040-Zero GP16 (LED) and GP20–23
(pads underneath only). The Dreamcast side keeps GPIO2–7 (see WIRING.md).

## Example: 6-pin 3.3 V micro-SD module

Pin order on the module: GND, MISO, CLK, MOSI, CS, 3V3 (no card-detect pin).

| Module | GND | MISO | CLK | MOSI | CS | 3V3 |
|---|---|---|---|---|---|---|
| Board | GND | 28 | 26 | 27 (Zero: 15) | 9 (Zero: 14) | 3V3 |

## Which VCC

* **Module with a regulator and a level shifter** (the common blue AliExpress "Micro SD
  Card Adapter": a 3-pin regulator such as AMS1117-3.3 and a 14-pin 74LVC125): feed
  **5 V** to VCC, from the board's VBUS/5V pin. On 3.3 V its regulator drops the card's
  supply too low. Its logic pins are fine with the RP2040's 3.3 V signals.
* **Bare slot / module without a regulator**: 3V3 to VCC.
* Either way: a 10 µF capacitor across the card's supply close to the slot (cards draw
  current spikes when writing).

## What the firmware does

The card is the Dreamcast's SD card (the same emulation the Pi's `dcsd` serves; when `dcsd` is
connected it takes precedence). Status lines: `SD card: N MB SDHC/SDXC in the slot`, `SD card
slot: no card (no answer)`, `SD card: removed or not answering`. Any FAT32 card the Dreamcast's
SD loaders accept works; SDSC (2 GB and smaller) and SDHC/SDXC are handled. SPI clock 12.5 MHz
(`-DDC_SDC_HZ=...` to change). A run of blocks the Dreamcast reads is one CMD18 on the card, bytes move in bulk (about 1.4 MB/s at 12.5 MHz), and every block's CRC is checked: a block damaged on the wires is read again before the Dreamcast gets it. The search for a card
pauses while the Dreamcast uses the serial port (a search costs a few ms of the main loop); a
card that is already found stays in use.

## Saves to and from a computer (ESP32 web page)

With the ESP32 board, the page (*SD card*) shows the card's files: open folders, download a
file, upload files into the open folder, make a folder, delete. That is the way to copy VMU
saves and openMenu's files to and from a computer or phone over Wi-Fi.

* **Shared, the Dreamcast first.** The card stays the Dreamcast's card. The page lists and
  downloads at any time, between the Dreamcast's own requests (its blocks always go first).
* **Writing from the page** (upload, delete, new folder) takes the card for the moment it
  writes: once the Dreamcast has left the card alone for 3 s (the page waits up to 20 s), the
  Dreamcast's requests wait meanwhile, and the card goes back as soon as the file is done, at once
  when the Dreamcast asks (an upload then pauses and goes on after it), else after 2 s.
* After the Dreamcast wrote, the page reads the FAT again. The other way round a program that
  had the card open (openMenu at its menu) may keep old file information: reset the Dreamcast
  after changing files from the page, before saving from a game.
* The card must be FAT32 (as the Dreamcast's SD loaders need anyway). Long file names work.
* Speed: downloads run at the Wi-Fi's pace (the card reads ~1.4 MB/s); uploads are written
  block by block, roughly 150-250 KB/s, plenty for saves.
* **The Dreamcast's writes:** up to four blocks (2 KB) may wait in the cable for the card while
  the Dreamcast sends the next one, so the card's programming time is no longer added to every
  block; blocks in a row go to the card as one multi-block write (CMD25). When the Dreamcast ends
  its write (the stop token of a multi-block write, or a single-block write) it is held busy, as a
  card holds it, until every block is on the card and the card has settled: KallistiOS waits
  500 ms for busy but only ~50 ms for the data of a read, so a read straight after a write failed
  while blocks still waited in the cable (dccheck, 2026-12-04). Nothing waits in the cable once
  the Dreamcast's write call has returned.
* When the Pi's dcsd serves the Dreamcast's SD card, the slot is not used and the page says so.
