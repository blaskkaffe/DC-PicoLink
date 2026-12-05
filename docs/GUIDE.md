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
`ci-binaries` branch). You need:

| For | File |
|---|---|
| RP2040 on a Pico (alone, DreamPi) | `dc-picolink-<version>-250mhz.uf2` |
| RP2040-Zero in the stack | `dc-picolink-<version>-zero-stack-250mhz-debug.uf2` |
| ESP32 alone or in the stack | `dc-picolink-esp32-zero-stack-modem-<version>-merged.bin` (first time) |
| ESP32, later updates from its page | the `...-app.bin` of the same build |

You can also build them yourself: [Building from source](#building-from-source).

## How to flash

**An RP2040 (Pico or Zero):**

1. Hold the **BOOT** button (BOOTSEL on a Pico) and plug the board into a computer.
2. A drive called **RPI-RP2** appears.
3. Copy the `.uf2` file onto it. The board restarts by itself. Done.

**An ESP32-S3 (the first time):**

1. Hold the **BOOT** button and plug the board into a computer.
2. Open Espressif's web flasher in Chrome or Edge: <https://espressif.github.io/esptool-js/>.
   Click *Connect* and pick the board.
3. Add the `...-merged.bin` file at address **0x0** and click *Program*.
   (Or on the command line: `pip install esptool`, then
   `esptool.py --chip esp32s3 write_flash 0x0 dc-picolink-esp32-...-merged.bin`.)
4. Unplug and plug in again.

After that, update the ESP32 from its own page (*Firmware update*, the `...-app.bin`): no button,
and your settings stay. The merged file erases the saved settings (Wi-Fi, DCNow! ID, switches).

## First setup of the ESP32 (builds 1 and 3)

1. Power the box (any USB phone charger).
2. On your phone or computer join the Wi-Fi **DC-PicoLink-XXXX**, password `dreamcast`.
3. Open <http://192.168.4.1>.
4. Under **Wi-Fi**, tap *Search*, pick your home network, type its password, save.
5. At the top of the page choose **DCNow!** or **DCNet**.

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

1. **Flash** the ESP32 with the `...-modem-merged.bin` ([how](#how-to-flash)).
2. **For the BBA**, wire the W5500 module to the ESP32:

   | ESP32-S3 | W5500 module |
   |---|---|
   | 3V3 | 3.3V |
   | GND | GND |
   | GPIO12 | SCLK |
   | GPIO11 | MOSI |
   | GPIO13 | MISO |
   | GPIO10 | CS (SCS) |
   | GPIO9 | INT |

   Plug a network cable from the module into the Dreamcast's BBA.
3. **For the modem**, plug the USB modem into the ESP32's USB-C socket with the OTG adapter, and
   join the modem to the Dreamcast's modem with the phone cord. The ESP32 is then powered from
   its **5V pin** (the USB-C socket now belongs to the modem); check that the modem gets 5 V.
4. **Set up** the box ([First setup](#first-setup-of-the-esp32-builds-1-and-3)).
5. **On the Dreamcast:**
   * Modem: dial any number. The box answers like DreamPi.
   * BBA: leave the game's network settings on DHCP, or use IP `192.168.98.100`, mask
     `255.255.255.0`, gateway and DNS `192.168.98.1`.
6. Watch the LED: it turns **orange** (modem) or **magenta** (BBA), blinks slowly while it
   connects, then shines steadily when you are online.

The ESP32 alone never blinks the red "no cable" code: it only does that once it has had an
RP2040 joined to it.

---

## Build 2: the RP2040 alone

**What it does:** a fast coder's cable, a W5500 network card and an SD card in one, on a computer's
USB. With a **DreamPi** (a Raspberry Pi with the DreamPi software) the Dreamcast gets online.

### You need

* a **Raspberry Pi Pico** (or another RP2040 board: go by the GPIO numbers)
* a **DC SD Adapter V2** for the serial port, plus an **SD extender / "sniffer" board** to
  solder to (or an internal install on the serial port's pins)
* a **1 kΩ** resistor (and a **10 kΩ** one, optional)
* wire, a soldering iron
* a Raspberry Pi with DreamPi, or a Linux computer
* optional: a 3.3 V microSD module for a real SD card ([SD-SLOT.md](../hardware/SD-SLOT.md))

### Steps

1. **Wire** the Pico to the SD sniffer's contacts:

   | Pico | SD contact (full-size) | Dreamcast signal |
   |---|---|---|
   | GPIO2 | 5 CLK | CTS (clock) |
   | GPIO3 | 2 CMD | TXD |
   | GPIO4 | 7 DAT0 | RXD |
   | GPIO5 | 1 DAT3 | RTS |
   | GPIO6 → **1 kΩ** → GPIO2 | – | lets the cable say "wait" |
   | GND | 3 and 6 VSS | ground |
   | GPIO7 → **10 kΩ** → | 4 VDD | "is the Dreamcast on?" (optional) |

   Never join the Dreamcast's 3.3 V straight to the Pico's 3V3. More pictures and the microSD
   contact numbers: [WIRING.md](../hardware/WIRING.md).
2. **Flash** the Pico with `dc-picolink-<version>-250mhz.uf2` ([how](#how-to-flash)).
3. **Plug** the Pico into the Raspberry Pi with DreamPi.
4. **Install the DreamPi add-on:** copy `dc-picolink-dreampi-setup.sh` (from Releases) to the Pi and
   run `sudo bash dc-picolink-dreampi-setup.sh`. It adds its own files and leaves DreamPi's alone.
5. **For serial games** (Netlink, Quake III over serial): in DreamPi's `netlink_config.ini` set
   `port = /dev/dccable`.
6. **For W5500 programs:** DHCP, or IP `192.168.98.100`, mask `255.255.255.0`, gateway and DNS
   `192.168.98.1`.
7. **Check:** `sudo dreampi-snapshot` shows what is going on; `journalctl -fu dcsd` shows the cable's own lines.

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

### Steps

1. **Flash both boards first** (easier before soldering): the Zero with
   `...-zero-stack-...uf2`, the ESP32 with `...-modem-merged.bin` ([how](#how-to-flash)).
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
   GP14): they have other jobs. The full table is in the [README](../README.md#the-stack-which-pins-are-joined).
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

5. **Optional SD card:** a microSD module on GP26 (CLK), GP15 (MOSI), GP28 (MISO), GP14 (CS), plus
   power and GND ([SD-SLOT.md](../hardware/SD-SLOT.md)).
6. **Power it** from **one** USB socket only (a phone charger). Never two USB cables at once.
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

## When something doesn't work

1. Open the page and look at **Status lines** and the log.
2. The first status line says which firmware version runs: both boards should come from the
   same release.
3. Make sure only one USB cable is plugged in.
4. Ask for help with the log and the version line (GitHub issues). The full test list is in
   [TESTING.md](TESTING.md).

## Building from source

Most people can skip this and use the ready files. You need a Linux computer (or WSL on Windows).

**RP2040** (Pico SDK 2.1.1 and `gcc-arm-none-eabi`):

```sh
# Pico alone
cmake -S firmware -B build -DPICO_BOARD=pico -DDC_SYS_KHZ=250000 && make -C build
# RP2040-Zero in the stack
cmake -S firmware -B build-zero -DPICO_BOARD=pico -DDC_SYS_KHZ=250000 -DDC_BOARD=zero-stack && make -C build-zero
```

The file to flash is `build*/dc_usb_serial.uf2`.

**ESP32-S3** (ESP-IDF 5.4):

```sh
cd esp32
idf.py set-target esp32s3
idf.py -B build-modem -D SDKCONFIG=build-modem/sdkconfig \
       -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.zero-stack;sdkconfig.modem" build
idf.py -B build-modem -p /dev/ttyACM0 flash
```

Tests without hardware: `tools/run-tests.sh`. More detail: [README](../README.md#building) and
[esp32/README.md](../esp32/README.md).
