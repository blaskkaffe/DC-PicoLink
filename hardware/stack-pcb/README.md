# Stack PCB: RP2040-Zero + ESP32-S3 SuperMini with an SD-card plug

> ⚠️ Not made or tested yet. Routed by hand and checked with KiCad's DRC (0 errors, 0 unconnected).
> Check the points under **Before ordering** against your own parts first.

The middle board of a 3-board stack ([../ESP32.md](../ESP32.md#the-rp2040-zero--esp32-s3-supermini-stack-spi-link)):
the RP2040-Zero on its top face, the ESP32-S3 SuperMini on its bottom face, joined by long pins.
Its far end is shaped like a full-size SD card and goes into the slot of the DC SD adapter, so the
stack plugs straight into the Dreamcast's serial port. 18 mm wide (the modules' width), 24 mm at the
card end (an SD card's width: the slot needs it), 69.4 mm long.

![top and bottom](render.png)

Every track is drawn by hand in `gen_board.py`, in the manner of the hand-taped boards of the
seventies and eighties: no corners, only arcs. Lines that travel together keep one pitch and turn on
concentric arcs, and every track meets its pad or via through a soft flare (a teardrop). The five
card lines run straight down from their contacts and ease into the ribbon holes with one short S
(their lengths agree within 0.4 mm, far below anything that matters at these speeds). The parts double as
bridges (tracks pass under R1 and between the pads of C1 and R3), so the whole board needs only
**4 vias**: the two ground contacts, the card's 3.3 V and the Dreamcast's 3.3 V on its way to R2.

On the board:

* **SD card end**: the Dreamcast lines on the card's contacts, wired as the DC SD adapter does
  (SPI over the serial port: TXD = MOSI, RXD = MISO, RTS = CS, CTS = SCK; [../WIRING.md](../WIRING.md)):
  contact 1 (CS) GP12 = DC RTS, 2 (CMD) GP10 = DC TXD, 3 and 6 GND, 4 the Dreamcast's 3.3 V,
  5 (CLK) GP9 = DC CTS, 7 (DAT0) GP11 = DC RXD.
* **Ribbon-cable row** (7 holes, 2.54 mm) right behind it, with the same signals: RXD, CTS, 3V3, GND,
  5V, TXD, RTS (power together, ground between the two supplies; the Dreamcast serial pin numbers
  4, 7, 10, 3, 1, 5, 6 are printed on the back).
  The card end is wired straight into these holes on the contact face; the two ground contacts drop
  through vias to a ground plane that fills the label face of the card end and reaches the GND hole.
  The card end can be **cut off along the printed line**
  and the stack wired to a serial plug with a ribbon cable instead.
* **5 V in**: ribbon hole 5, through D1 into the stack's 5V. The SD slot has no 5 V (its
  3.3 V is the Dreamcast's, sized for an SD card, and is only used for sensing here): power the stack
  through this hole (the Dreamcast's serial pin 1, or a charger) or a USB port. See [../ESP32.md#power](../ESP32.md#power).
* **W5500 row** (6 holes, under the ribbon row): SCK, MISO, CS, GND, 3V3, MOSI for a W5500 Ethernet
  module on six jumper wires. The module is fed from the Zero's 3.3 V (every W5500 module takes 3.3 V;
  not all take 5 V); its 5V, RST and INT pins stay free. GND and 3V3 sit right under the ribbon's GND
  and 5V. The four signals come from ESP32 pins that reach
  this board where the Zero has nothing: IO43 (CS), IO44 (MISO), IO1 (SCK), IO11 (MOSI). The ESP32
  firmware for this board: add `sdkconfig.stack-pcb` (with the modem build also
  `sdkconfig.stack-pcb-modem`, which turns the serial console off: the W5500 has its pins; the log is
  on the web page as always).
* R1 1 kΩ GP13 → GP9 (flow control; through-hole, under the Zero), R2 10 kΩ GP29 → the Dreamcast's
  3.3 V (power sense).
* **microSD socket** for the slot card ([../SD-SLOT.md](../SD-SLOT.md): GP26 SCK, GP15 MOSI, GP28 MISO,
  GP14 CS) between the card end and the stack, on the ESP32's face, the card going in from the right
  edge seen from the blue (ESP32) side, which faces up (away from both USB ports). With 10 µF on its supply and a 10 kΩ pull-up on CS (R3, so the card stays deselected while
  the cable boots); MISO's pull-up is the RP2040's own (the firmware turns it on), and DAT1/DAT2 are
  left open, as SPI mode allows.

Same pin map and firmware as the soldered stack: cable `-DDC_BOARD=zero-stack`, ESP32 `sdkconfig.zero-stack`.

## Parts

| Ref | Part | Package | Face |
|---|---|---|---|
| J4 | **TF-01A** push-push microSD socket (Korean Hroparts, LCSC C91145, ~0.1-0.2 USD) | SMD | bottom |
| D1 | B5819W, **or** 1N5819 lying flat (7.62 mm); band toward the 5V pin (the bar on the silk) | SOD-123 **or** DO-41 | bottom, under the ESP32 at the USB end |
| R2 | 10 kΩ, **or** ¼ W lying flat (7.62 mm) | 0805 **or** axial | bottom, under the ESP32 |
| R3 | 10 kΩ (card CS pull-up), **or** standing (2.54 mm) | 0805 **or** axial | bottom, beside the socket |
| C1 | 10 µF (card supply), **or** a radial with 2.0–2.2 mm leads standing, + to the hole marked + | 0805 **or** radial | bottom, beside the socket |
| R1 | 1 kΩ, lying flat, leads at 10.16 mm | axial | bottom, under the ESP32 |
| – | long 2.54 mm pin headers (≥ 15 mm), 2 × 9 + 5 | | |
| – | optional: 7-pin 2.54 mm header for the ribbon cable, 6-pin for the W5500 | | |

Every small part except R1 takes either an SMD part (the main choice: 0805 or SOD-123, iron-friendly
pads) or a leaded one: its footprint has both, the SMD pads in line with the holes. D1, R2 and R1 lie
under the ESP32, where the plastic spacers leave room: D1 across the USB end, its cathode right
beside the stack's 5V pin, 5 V in arriving down the red face; R2 in the middle, fed with the
Dreamcast's 3.3 V down the blue face, GP29 leaving straight across the red face to its pin. R1 is
through-hole only: it is the bridge between GP13 and GP9, and every line entering the stack runs
under its body; an SMD part there would need six more vias. C1 and R3 stand
on the blue face right beside the socket's pins, in line with them, so the pins' lines run straight
out between their leads; the blue face faces up, so their height does not matter. The socket's pins
are 1.1 mm apart.

The socket's land pattern is the one Bus Pirate 5 uses for the same part (checked against two other
open designs: they agree within 0.1 mm). Pins 1-8 are the microSD contacts in the usual order, pin 9
the card switch (not used).

## The stack pins

The Zero has 8 holes down each side and 7 along its bottom edge (GP8, GP9 … GP13, GP14): the corner
holes GP8 and GP14 are both the last side hole and the ends of the bottom row. The board has a hole
under each. The mark beside each hole (both faces) says how it is fitted:

* no mark: **one long pin through all three boards** (5V, GND; the six link pins GP3-GP8 ↔ ESP32 GPIO2-7);
* **z**: a pin from the Zero into this board only, **cut flush underneath** before the ESP32 goes on:
  3V3, GP29, GP28, GP26, GP15, GP14 and the bottom row GP9-GP13 (these must never reach the ESP32,
  see the table in ESP32.md);
* **e**: a pin from the ESP32 into this board only, **cut flush on top**; the Zero gets no pin there
  (its GP0, GP1, GP2 and GP27 are unused): IO43, IO44, IO1, IO11 for the W5500.

Every hole carries a signal, so none could be left out.

## Before ordering

* **SD contact positions**: they come from KiCad's SD socket footprints (two makers agree), not
  from a measured card. Print the board 1:1 and lay an SD card on it: the seven gold contacts
  must sit on the seven pads.
* **Your adapter's wiring**: the pin mapping is the standard one for these adapters (the jj1odm
  design that KallistiOS and DreamShell expect), and your own serial plug's labels match it. To be
  certain, check with a multimeter between the adapter's serial plug and its slot: CTS → card
  contact 5, TXD → 2, RXD → 7, RTS → 1, 3.3 V → 4, GND → 3 and 6.
* **Which way up**: the contacts are on the ESP32's face (the blue side in the pictures), which faces
  up in the adapter: the ESP32 is on top and the Zero underneath. The Zero then hangs about
  7 mm below the card (2.5 mm spacer + board + its USB-C socket): check the gap to the table.
  The power plug sits right above the adapter, and the stack starts where the card leaves the slot.
* **Card end length**: 22 mm, for an adapter that takes ~20 mm of the card (about 12 mm of a card
  sticking out, as in the photo). If more of your card goes in, raise `CARD` in `gen_board.py`.
* **Board**: 1.6 mm, **ENIG** (gold) finish: the contacts rub on the slot's springs. An SD card is
  2.1 mm thick. If the board is loose in the slot, a strip of Kapton on the top face of the card
  end takes up the play.
* The hole positions assume the Zero's and the SuperMini's first pin about 1.3 mm from the USB end,
  as in ESP32.md. Check with calipers.

## Assembly

1. Everything goes on the bottom (blue) face: the microSD socket, C1, R3, R2 and D1 (band at the
   printed bar, toward the 5V pin), then R1 lying flat. Leaded parts: leads cut flush on top (the
   Zero sits there).
2. The four **e** holes first: a pin from below in each (header plastic underneath, like the ESP32's
   other pins), soldered on top and cut flush there.
3. Zero on top, face up, USB at the square end. Long pins through all its holes except the **e** ones;
   solder the top joints.
4. Cut the **z** pins flush underneath (the bottom row too). Kapton on the ESP32's back is a good idea
   (the board's tracks run under it). ESP32 face down onto the long pins and the **e** pins, USB at the
   same end; solder.
5. Before power: with a meter, check that the Zero's 3V3 and the ESP32's 3V3 are **not** joined,
   and that SD contact 4 does not touch either 3V3.

## Files

* `gen_board.py`: the whole board as a script (outline, parts, nets, labels): edit here.
  The routing is at the end: `wire()` rounds each corner of a path into a true arc track, and
  `offset()` makes a parallel line that turns on concentric arcs.
* `make.sh`: generate → DRC (stops on any error) → Gerbers, drill, pictures. Needs KiCad 7:
  `./make.sh build`.
* `dc-picolink-stack.kicad_pcb` / `.kicad_pro`: the finished board (KiCad 7+). No schematic: the nets
  are in `gen_board.py`.
