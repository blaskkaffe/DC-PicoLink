# DC-PicoLink, the simple guide

> ⚠️ This project is still being tested. Some parts have worked on a real Dreamcast, others only
> in tests (the [README](../README.md) says which). Build it on hardware you can afford to lose,
> and check every wire twice before you plug anything in.

## What does it do?

The Dreamcast came out in 1998 and went online with a phone modem. The phone servers are long
gone, but fans run new servers, and games can still connect online if something gives the Dreamcast
a way to the Internet.

There are multiple ways to connect and one of the most popular is the [DreamPi](https://github.com/Kazade/dreampi).

DC-PicoLink does almost the same thing but at a fraction of the cost, size and power consumption of a DreamPi setup. 
It also has many features that don’t exist on DreamPi by default like the serial cable, W5500, BBA routing and switching between the default network (DCNow!) and DCNet, the network used by Flycast.

Think of it as a **translator**: the Dreamcast thinks it is
talking to a modem, a network card or an SD card. Really it is talking to a
tiny modern board that passes everything on to your home Wi-Fi.

It is made of two small boards. You can use either alone, or both together:

| Board | Job | Alone it is... |
|---|---|---|
| **RP2040** (a Raspberry Pi Pico or RP2040-Zero) | sits on the Dreamcast's **serial port** (the little port at the back) and pretends to be a coder's cable, a W5500 network card and an SD card | a cable for a computer or a DreamPi |
| **ESP32-S3** (a SuperMini) | talks to the **Internet** over Wi-Fi, does what a DreamPi does, has a web page for settings | a DreamPi in a matchbox, for a USB modem or the Broadband Adapter |
| **Both, stacked** ("the stack") | everything: the Dreamcast's serial port to Wi-Fi, no computer needed | |

Which one do you want?

* **I have a Broadband Adapter or the original modem and a USB modem, and want Wi-Fi, no computer:** the [ESP32 alone](#build-1-the-esp32-alone).
* **I already have a DreamPi or a PC and want a fast serial cable / W5500 / SD card:** the [RP2040 alone](#build-2-the-rp2040-alone).
* **I want one small box on the serial port that does everything:** [the stack](#build-3-the-stack).

What has been tried on real hardware so far, and which games work: [STATUS.md](STATUS.md).

Two add-ons fit on top, each on its own:

* **[Add-on A: an SD card reader](#add-on-a-an-sd-card-reader-on-the-rp2040)** on the RP2040: a real microSD card becomes
  the Dreamcast's SD card (openMenu settings, VMU saves); with the ESP32 you copy its files over Wi-Fi.
* **[Add-on B: a W5500 Ethernet module](#add-on-b-a-w5500-ethernet-module-on-the-esp32)** on the ESP32: a socket for the
  Dreamcast's Broadband Adapter, or a wired Internet connection instead of Wi-Fi.

## Words you will see

| Word | Means |
|---|---|
| **Flash** | put the firmware (the board's program) on a board |
| **UF2** | the RP2040's firmware file: you copy it onto the board like onto a USB stick |
| **.bin** | the ESP32's firmware file |
| **Serial cable** | the Dreamcast's serial port used as a modem: games like Quake III and Alien Front Online can go online that way |
| **W5500** | a network chip. KallistiOS homebrew and patched games can use one on the serial port; the RP2040 pretends to be it |
| **BBA** | the Dreamcast's Broadband Adapter (the network card that replaces the modem) |
| **DCNow!** | dreamcast.online: shows who is online. The default |
| **DCNet** | flyinghead's Dreamcast network: a second way online for the same games |
| **The page** | the ESP32's web page: settings, status and log |

## Where to get the firmware

Ready-made files are on the [Releases page](https://github.com/blaskkaffe/DC-PicoLink/releases) (and newer test builds on the
`ci-binaries` branch). There are only two firmware files, one per board:

| For | File |
|---|---|
| the RP2040 (RP2040-Zero or Pico, alone or in the stack) | `dc-picolink-<version>-rp2040.uf2` |
| the ESP32 (alone or in the stack; first flash and every update) | `dc-picolink-<version>-esp32.bin` |

The same RP2040 file works on a Zero and on a Pico: it sees which board it is on. The ESP32 file
is the whole firmware; the ESP32's page takes the same file for updates and keeps your settings.
The release also has `dc-picolink-<version>-dreampi-setup.sh`, for a DreamPi (build 2).

You can also build them yourself: [Building from source](#building-from-source).

## How to flash

**An RP2040 (Pico or Zero):**

1. Hold the **BOOT** button (BOOTSEL on a Pico) and plug the board into a computer.
2. A drive called **RPI-RP2** appears.
3. Copy the `.uf2` file onto it. The board restarts by itself. Done.

You only do this once. After that, in a stack (build 3) or with the cable on the ESP32's USB
socket, update the RP2040 from the ESP32's page: *Firmware update* → *Cable (.uf2)*. No button and
no computer: the ESP32 sends the file over the stack's pins, the RP2040 keeps it, checks it, and
only then copies it over its old program and restarts. Keep the power on for that last part
(about 2 seconds); if the power goes just then, do the BOOT-button way above once.

**An ESP32-S3 (the first time):**

1. Hold the **BOOT** button and plug the board into a computer.
2. Open Espressif's web flasher in Chrome or Edge: <https://espressif.github.io/esptool-js/>.
   Click *Connect* and pick the board.
3. Add the `...-esp32.bin` file at address **0x0** and click *Program*.
   (Or on the command line: `pip install esptool`, then
   `esptool.py --chip esp32s3 write_flash 0x0 dc-picolink-<version>-esp32.bin`.)
4. Unplug and plug in again.

After that, update from the box's own page: the **Update** button in the top bar. It shows which
version each board runs and the newest one on GitHub (releases, or the newest test build if you
choose that), and one button updates both: the ESP32 first, then the cable over the stack's pins.
No buttons on the boards, and your settings stay. Tick *show a note* to be told when a new version
is out (the box never installs anything by itself). Files by hand go in the same window. Flashing
over USB erases the saved settings (Wi-Fi, DCNow! ID, switches); the page never does.

The page also opens as `https://` (for browsers that insist): the box makes its own certificate,
so the browser warns once that nobody vouches for it; accept it for this address.

## First setup of the ESP32 (builds 1 and 3)

1. Power the box (any USB phone charger).
2. On your phone or computer join the Wi-Fi **DC-PicoLink-XXXX**, password `dreamcast`.
3. Open <http://192.168.4.1>.
4. Under **Wi-Fi**, tap *Search*, pick your home network, type its password, save.
5. At the top of the page choose **DCNow!** or **DCNet**. It works for every way online (modem, serial
   cable, W5500, Broadband Adapter) and counts from the next call or the next start of a game.

The page is now also on your home network (its address is shown under Wi-Fi, and
<http://dreampi.local> works on most phones and computers).

---

## Build 1: the ESP32 alone

**What it does:** the Dreamcast's own modem or its Broadband Adapter gets online through Wi-Fi,
the way a DreamPi does it.

### You need

* an **ESP32-S3 SuperMini** (the common one, ESP32-S3FH4R2, has 2 MB of extra memory, PSRAM: get that one)
* a USB-C cable and a USB phone charger
* for the **modem**: a USB **voice** modem (the Conexant-based ones used with DreamPi), a USB-C OTG
  adapter, a phone cord and a line voltage inducer
* for the **BBA**: a **W5500 Ethernet module**, 7 jumper wires, a network cable
* a soldering iron, or a breadboard and jumper wires

### Steps

1. **Flash** the ESP32 with `dc-picolink-<version>-esp32.bin` ([how](#how-to-flash)).
2. **For the BBA**, wire a W5500 module to the ESP32: [Add-on B](#add-on-b-a-w5500-ethernet-module-on-the-esp32).
   Plug a network cable from the module into the Dreamcast's BBA.
3. **For the modem**, plug the USB modem into the ESP32's USB-C socket with the OTG adapter, and
   join the modem to the Dreamcast's modem with the phone cord. The ESP32 is then powered from
   its **5V pin** (the USB-C socket now belongs to the modem); check that the modem gets 5 V.
4. **Set up** the box ([First setup](#first-setup-of-the-esp32-builds-1-and-3)).
5. **On the Dreamcast:**
   * Modem: dial any number. The box answers like DreamPi.
   * BBA: leave the game's network settings on DHCP, or use IP `192.168.98.100`, mask
     `255.255.255.0`, gateway and DNS `192.168.98.1`. For DCNet use DHCP: with a fixed address the
     game plays on DCNow!, and the page says so.
6. Watch the LED: it turns **orange** (modem) or **magenta** (BBA), blinks slowly while it
   connects, then shines steadily when you are online.

The ESP32 alone never blinks the red "no cable" code: it only does that once it has had an
RP2040 joined to it.

---

## Build 2: the RP2040 alone

**What it does:** a fast coder's cable, a W5500 network card and an SD card in one, on a computer's
USB. With a **DreamPi** (a Raspberry Pi with the DreamPi software) the Dreamcast gets online.

### You need

* an **RP2040-Zero** or a **Raspberry Pi Pico**. Both are wired the same way as the stack, so you
  can add the ESP32 later without moving a wire.
* a **DC SD Adapter V2** for the serial port, plus an **SD extender / "sniffer" board** to
  solder to (or an internal install on the serial port's pins)
* a **1 kΩ** resistor (and a **10 kΩ** one for the optional sense wire, RP2040-Zero only)
* wire, a soldering iron
* a Raspberry Pi with DreamPi, or a Linux computer
* optional: an SD card reader ([Add-on A](#add-on-a-an-sd-card-reader-on-the-rp2040))

### Steps

1. **Wire** the board to the SD sniffer's contacts (the same pins as the stack; the
   [picture in build 3](#the-whole-wiring-in-one-picture) shows them on the Zero's bottom edge):

   | RP2040-Zero | Pico (pin) | SD contact (full-size) | Dreamcast signal |
   |---|---|---|---|
   | GP9 | GP9 (12) | 5 CLK | CTS (clock) |
   | GP10 | GP10 (14) | 2 CMD | TXD |
   | GP11 | GP11 (15) | 7 DAT0 | RXD |
   | GP12 | GP12 (16) | 1 DAT3 | RTS |
   | GP13 → **1 kΩ** → GP9 | GP13 (17) → **1 kΩ** → GP9 | – | lets the cable say "wait" |
   | GND | GND (13 or 18) | 3 and 6 VSS | ground |
   | GP29 → **10 kΩ** → | – (none on a Pico) | 4 VDD | "is the Dreamcast on?" (optional) |

   Never join the Dreamcast's 3.3 V straight to the board's 3V3. A Pico has no sense wire (its
   GP29 is used inside the Pico; the firmware notices); it sees the Dreamcast switched on by its signals. The microSD
   contact numbers: [WIRING.md](../hardware/WIRING.md).
2. **Flash** the board with `dc-picolink-<version>-rp2040.uf2` ([how](#how-to-flash)).
3. **Plug** the board into the Raspberry Pi with DreamPi.
4. **Install the DreamPi add-on:** copy `dc-picolink-<version>-dreampi-setup.sh` (from Releases) to
   the Pi and run `sudo bash dc-picolink-<version>-dreampi-setup.sh`. It adds its own files and leaves DreamPi's alone.
5. **For serial games** (Netlink, Quake III over serial): in DreamPi's `netlink_config.ini` set
   `port = /dev/dccable`.
6. **For W5500 programs:** DHCP, or IP `192.168.98.100`, mask `255.255.255.0`, gateway
   `192.168.98.1` and the DNS the installer printed at the end (usually `192.168.98.1`, DreamPi's own).
7. **Check:** `sudo dreampi-snapshot` shows what is going on; `journalctl -fu dcsd` shows the cable's own lines.

**Adding the ESP32 later:** the board is already wired for it. Join the six link pins GP3-GP8 to
the ESP32's GPIO2-GPIO7, plus 5V (a Pico's VBUS, pin 40) and GND, as in build 3, step 3, and flash
the ESP32. The Dreamcast wires stay where they are.

---

## Build 3: the stack

**What it does:** one small box on the serial port: serial cable, W5500 and SD card towards the
Dreamcast, Wi-Fi and everything DreamPi does towards the Internet. With a W5500 module and a USB
modem added, it does build 1's jobs too.

### You need

* an **RP2040-Zero** and an **ESP32-S3 SuperMini** (the ESP32-S3FH4R2 kind, with PSRAM)
* the Dreamcast side as in build 2: a **DC SD Adapter V2** with an SD sniffer, a **1 kΩ** resistor,
  a **10 kΩ** one (optional)
* **Kapton tape** (to keep the two boards' backs apart), short wires or pin headers, a soldering iron
* a USB-C cable and a phone charger
* optional: a microSD module (the Dreamcast's SD card, files on the page), a W5500 module (BBA or
  wired Internet), a USB voice modem

### The whole wiring in one picture

![RP2040-Zero + ESP32-S3 SuperMini: complete wiring and pinout](images/wiring-stack.png)

The boards are drawn side by side; in the real stack the SuperMini lies face down under the Zero,
so each soldered pin sits right under its partner. The SD card module and the W5500 module are the
optional [add-ons](#add-on-a-an-sd-card-reader-on-the-rp2040).

### Steps

1. **Flash both boards first** (easier before soldering): the Zero with
   `...-rp2040.uf2`, the ESP32 with `...-esp32.bin` ([how](#how-to-flash)).
2. **Stack them:** the Zero on top, face up; the ESP32 under it, face down; both USB sockets at the
   same end. Kapton tape between them.
3. **Solder only these pins** (counting from the USB end):

   | Zero | ESP32 | What |
   |---|---|---|
   | 5V | 5V | power |
   | GND | GND | ground |
   | GP3 | GPIO2 | "ESP32 ready" |
   | GP4 | GPIO3 | data ESP32 → Zero |
   | GP5 | GPIO4 | chip select |
   | GP6 | GPIO5 | clock |
   | GP7 | GPIO6 | data Zero → ESP32 |
   | GP8 | GPIO7 | "ESP32 has data" |

   **Never** join 3V3 to 3V3, and never the other left-side pins (GP29, GP28, GP27, GP26, GP15,
   GP14): they have other jobs. The full table is in the [README](OVERVIEW.md#the-stack-which-pins-are-joined).
4. **Wire the Dreamcast** to the Zero's bottom edge:

   | Zero | SD contact (full-size) | Dreamcast signal |
   |---|---|---|
   | GP9 | 5 CLK | CTS (clock) |
   | GP10 | 2 CMD | TXD |
   | GP11 | 7 DAT0 | RXD |
   | GP12 | 1 DAT3 | RTS |
   | GP13 → **1 kΩ** → GP9 | – | lets the cable say "wait" |
   | GND | 3 and 6 VSS | ground |
   | GP29 → **10 kΩ** → | 4 VDD | "is the Dreamcast on?" (optional) |

5. **Optional:** an SD card reader ([Add-on A](#add-on-a-an-sd-card-reader-on-the-rp2040)) and/or a W5500
   module ([Add-on B](#add-on-b-a-w5500-ethernet-module-on-the-esp32)).
6. **Power it** from **one** USB socket only (a phone charger), never two USB cables at once.
   **Or from the Dreamcast itself:** serial port pin 1 (+5 V) → a Schottky diode (SS14 or
   1N5819, the bar/stripe towards the boards) → the stack's 5V. This has worked with the SD card
   reader and a USB modem attached (no fuse needed in that test). The diode is a must: without it
   a USB cable plugged in later would push power into the Dreamcast. While the Dreamcast powers
   the stack, don't plug the Zero's USB into a computer.
7. **Check the link:** both LEDs show the lamp test (orange, green, blue, magenta), then breathe
   dim white together. Red flashing in twos means the boards don't hear each other: check the six
   link wires.
8. **Set up** the box ([First setup](#first-setup-of-the-esp32-builds-1-and-3)). The page should say
   *link: up*.
9. **On the Dreamcast:**
   * Serial games (Quake III, Alien Front Online...): choose the modem and dial any number. LED:
     **green**.
   * W5500 programs and openMenu: DHCP, or IP `192.168.98.100`, mask `255.255.255.0`, gateway and
     DNS `192.168.98.1`. LED: **blue**.

---

## Add-on A: an SD card reader on the RP2040

> 🧪 Partly tried on hardware: the Dreamcast has read and written a card in the reader (a fix for
> reads right after a write is waiting for its retest); the card's files on the ESP32's page are not
> tried yet. See [STATUS.md](STATUS.md).

**What it does:** a microSD card in a reader on the RP2040 becomes the Dreamcast's SD card. openMenu
keeps its settings and per-game VMU saves there, and other SD programs use it too. With the ESP32
(the stack), the page's *SD card* section shows the card's files: download saves to your phone or
computer, upload new ones, over Wi-Fi.

It works with build 2 and build 3, on the same pins. The reader is wired to the RP2040's
own pins, **never** to the Dreamcast's wires.

### You need

* a **microSD module** for 3.3 V boards: the small 6-pin kind (GND, MISO, CLK, MOSI, CS, 3V3), or
  the common blue "Micro SD Card Adapter" with a regulator (it has a 5 V pin)
* a **microSD card** formatted **FAT32** (2 GB and larger cards all work)
* 6 wires, a soldering iron; a **10 µF** capacitor across the module's power pins is a good idea

### Steps

1. **Wire** the module:

   | SD module | RP2040-Zero | Pico (pin) |
   |---|---|---|
   | CLK / SCK | GP26 | GP26 (31) |
   | MOSI / DI / CMD | GP15 | GP15 (20) |
   | MISO / DO / DAT0 | GP28 | GP28 (34) |
   | CS / DAT3 | GP14 | GP14 (19) |
   | GND | GND | GND (23 or 33) |
   | VCC | see below | see below |

   **Which power pin:**
   * a module **without** a regulator (6-pin, "3V3"): to the board's **3V3** (pin 36 on a Pico);
   * a module **with** a regulator (the blue one, a 3-legged chip on it): to the board's **5V**
     (VBUS, pin 40, on a Pico). On 3.3 V its regulator starves the card.

   In the stack these pins sit right over ESP32 pins: wire them from the outside, never join them
   to the ESP32 (see build 3, step 3).
2. **Firmware:** nothing to change. The normal firmware looks for a card every 2 seconds.
3. **Format** the card as FAT32 on a computer and put it in.
4. **Check:** the status lines (the page in the stack, `journalctl -fu dcsd` on DreamPi) say
   `SD card: N MB SDHC/SDXC in the slot`. In the stack, the LEDs flicker white whenever the
   Dreamcast reads or writes the card.
5. **On the Dreamcast:** start openMenu (or any SD program); it finds the card on the serial port.

**No card reader?** With the stack, the box can stand in for a card: the page, *Saves*, *Virtual SD card (testing)*.
openMenu then finds a card with its Serial VMU folder on it, and the files stay in the box's memory. A real card in
the slot always comes first. (Written, not tried on a Dreamcast yet.)

Good to know:
* On a DreamPi, the Pi's SD image (`dcsd`) is used instead while it runs; the reader waits.
* Copying files from the page: reset the Dreamcast afterwards, before you save from a game, so it
  reads the new file list.
* More detail: [SD-SLOT.md](../hardware/SD-SLOT.md).

---

## Add-on B: a W5500 Ethernet module on the ESP32

> 🧪 Not tried on hardware yet (written and tested on a computer only), neither as the BBA socket
> nor as the wired Internet connection. See [STATUS.md](STATUS.md).

**What it does:** gives the ESP32 a network socket. The box decides by itself what the socket is for:

* **a cable to your router** (the router answers within 10 s): the box's Internet connection,
  used ahead of Wi-Fi;
* **a cable to the Dreamcast's Broadband Adapter** (nothing answers, or the BBA speaks first):
  the Dreamcast's socket. It gets an address 192.168.98.x and goes online through Wi-Fi. LED: **magenta**.

One module does one job at a time. It works with build 1 (the ESP32 alone) and build 3 (the stack).

### You need

* a **W5500 Ethernet module** (the common blue or green board with a network socket and a 2×5 or 2×6 header)
* 7 wires, a soldering iron (or jumper wires on a breadboard)
* a network cable

### Steps

1. **Wire** the module to the ESP32-S3 SuperMini (all on the row next to 3V3 and GND):

   | W5500 module | ESP32-S3 |
   |---|---|
   | 3.3V (V33) | 3V3 |
   | GND | GND |
   | SCLK / SCK | GPIO12 |
   | MOSI / MO | GPIO11 |
   | MISO / MI | GPIO13 |
   | CS / SCS / SS | GPIO10 |
   | INT | GPIO9 |
   | RST, 5V | not connected |

   Use the module's **3.3V** pin, not its 5V one. In the stack, GPIO9-13 sit right under the
   RP2040-Zero's GP15 and GP26-29: wire the module from the outside and never join those pins to
   the Zero (see build 3, step 3).
2. **Firmware:** nothing to change. Every ESP32 build looks for the module at start-up.
3. **Check:** the page's status lines say `wired port: W5500 module found` (or `no W5500 module
   found ... off`: check the wires).
4. **Plug in the cable:**
   * to the router: the page shows the wired network as the Internet connection;
   * to the Dreamcast's BBA: in the game, DHCP, or IP `192.168.98.100`, mask `255.255.255.0`,
     gateway and DNS `192.168.98.1`. Games patched for DreamPi's BBA Link also work with the
     settings they already have.
5. **Power:** the module draws about 130 mA more. A good phone charger is enough.

---

## What the lights mean

Both boards' lights show the same thing at the same time.

**The colour says how the Dreamcast is connected** (the colours of the Dreamcast's own menu):
**orange** = modem, **green** = serial cable, **blue** = W5500, **magenta** = Broadband Adapter.

| You see | It means |
|---|---|
| orange, green, blue, magenta once | starting up (lamp test) |
| dim white, slowly breathing | ready, waiting for the Dreamcast |
| colour, blinking slowly | connecting |
| colour, steady and bright | online |
| short dips in the colour | data is moving |
| two quick white ticks now and then | DCNet is chosen (no ticks: DCNow!) |
| white flickers | the Dreamcast is using the SD card |
| white, blinking slowly | updating firmware: don't unplug |

**Red means a problem.** Count the flashes; they repeat after a pause:

| Red flashes | Problem | Try |
|---|---|---|
| 1 | no Internet | check the Wi-Fi on the page |
| 2 | the two boards don't hear each other | check the link wires; flash both from the same release |
| 3 | the link between them is damaged | shorter wires, better solder joints |

## Save backups (in testing)

The card **Save backups (testing)** at the bottom of the page keeps VMU saves in the ESP32's
flash (compressed: a new version of a save costs only the blocks that changed; up to 5
versions of each; when it is full, more games go before more versions: older versions go first,
and a game's last copy only when every game is down to one, the one played longest ago first) and copies them to a cloud folder
of yours. It is off until you tick **On**, and nothing in it runs while the Dreamcast is online.

* **Add saves**: a `.DCI` file, or a `.VMS` with its `.VMI`. Each save can be downloaded as `.DCI`.
* **Cloud**, folder `DC-PicoLink saves` with one folder per save: the newest as `.VMS` + `.VMI`
  (other tools read those), every version as `vNNNN.DCI`, and `state.txt`. A save changed on the
  box goes up within half a minute; every 2 minutes the box asks the cloud what changed there and
  fetches only that (everything is compared at start, on **Sync now** and every 6 hours). A save changed both here and in the cloud is kept twice: the
  cloud's copy gets `~C` after its name.
  * **WebDAV** (Nextcloud, ownCloud, Koofr, a NAS): the WebDAV address of your files (Nextcloud:
    `https://<server>/remote.php/dav/files/<user>/`), user name and password (an app password
    where the service has them).
  * **Google Drive**: Google wants a sign-in client of your own, made once (free, about 5
    minutes). The card's **Google sign-in client** section has the steps with links to the right
    pages of the Google Cloud console: create a project, turn on the Google Drive API, set up the
    Google Auth Platform (External, yourself as test user), create a client of the type *TVs and
    Limited Input devices*, and copy its ID and secret into the card. Then **Sign in with Google**:
    the card shows a code and a button that opens google.com/device; type the code in there and
    allow it. The box can see only the files it made.
    * A client left "in testing" keeps a sign-in for 7 days only; the card then says to sign in
      again. To keep it, publish the client (Google Auth Platform, Audience: Publish app). Google
      asks for a home page and a privacy policy for that: the project's README and
      [PRIVACY.md](PRIVACY.md) can be used. `drive.file` is a non-sensitive permission, so no
      review by Google is needed.

## When something doesn't work

1. Open the page and look at **Status lines** and the log.
2. The first status line says which firmware version runs: both boards should come from the
   same release.
3. Make sure only one USB cable is plugged in.
4. For network problems switch on the **Traffic log** on the page (it stays on after a restart):
   every packet between the Dreamcast and the box, one line each, and a *Download* that opens in
   Wireshark. With *save to the SD card* it also goes into the folder `DCPLINK` on the card in the
   RP2040's slot: every minute, after each call and when the Dreamcast is switched off, always in a
   pause of the Dreamcast's own card use (5 s without a request), so its SD work is never cut into.
5. Ask for help with the log and the version line (GitHub issues). The full test list is in
   [TESTING.md](TESTING.md).

## Building from source

Most people can skip this and use the ready files. You need a Linux computer (or WSL on Windows).

**RP2040** (Pico SDK 2.1.1 and `gcc-arm-none-eabi`):

```sh
# the RP2040 firmware (RP2040-Zero or Pico)
cmake -S firmware -B build-rp2040 -DPICO_BOARD=pico -DDC_SYS_KHZ=250000 -DDC_DIAG=1 -DDC_BOARD=zero-stack && make -C build-rp2040
```

The file to flash is `build-rp2040/dc_usb_serial.uf2`.

**ESP32-S3** (ESP-IDF 5.4):

```sh
cd esp32
idf.py set-target esp32s3
idf.py -B build-modem -D SDKCONFIG=build-modem/sdkconfig \
       -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.zero-stack;sdkconfig.modem" build
idf.py -B build-modem -p /dev/ttyACM0 flash         # or: the page takes build-modem/dc_picolink_esp32.bin
```

Tests without hardware: `tools/run-tests.sh`. More detail: [README](OVERVIEW.md#building) and
[esp32/README.md](../esp32/README.md).
