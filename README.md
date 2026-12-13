# DC-PicoLink

**Get your Sega Dreamcast online, without a computer or a DreamPi.**

DC-PicoLink is a small do-it-yourself box for the Dreamcast. It connects your Dreamcast to your
home Wi-Fi so that online games, the web browser and homebrew programs can reach the Internet,
the way a DreamPi does, and it can stand in for an SD card adapter and a coder's cable too.

> ⚠️ **This is a hobby project under development.** Some parts have been tried on real hardware,
> others not yet (see [what works](#what-works-today)). Build it on hardware you can afford to
> lose: a wiring mistake can damage a Dreamcast or the boards.

> Part of the **DC- Dreamcast family** of projects: [DC-DreamDash](https://github.com/blaskkaffe/DC-DreamDash/tree/unified) ·
> [DC-iBlueControlMod](https://github.com/blaskkaffe/DC-iBlueControlMod/tree/unified) ·
> [DC-BlueRetro](https://github.com/blaskkaffe/DC-BlueRetro/tree/unified) ·
> [DC-openMenu-Virtual-Folder-Bundle](https://github.com/blaskkaffe/DC-openMenu-Virtual-Folder-Bundle/tree/unified) ·
> [DC-Pico2Maple](https://github.com/blaskkaffe/DC-Pico2Maple/tree/unified). Each works alone; the shared plan is in [docs/unified](docs/unified/README.md).

## What it is

Two small, cheap boards stacked on top of each other:

* an **RP2040-Zero** that plugs into the Dreamcast's serial port (the "cable"), and
* an **ESP32-S3 SuperMini** with Wi-Fi (the "box").

Together they do what a DreamPi (a Raspberry Pi with a modem) does, in something about the size of
a matchbox. You set it up from a web page on your phone or computer.

## What it can do

| | |
|---|---|
| 🌐 **Get games online** | Through the Dreamcast's own modem (with a USB modem plugged into the box), the serial port, or the Broadband Adapter (into the box's W5500 module or a USB Ethernet adapter). It works like a DreamPi: Dreamcast Live, DCNow!, DCNet, the VPN for games that need it, port forwarding. |
| 💾 **Act as an SD card** | Put a microSD card in the cable's slot: programs like openMenu use it for settings and memory card (VMU) backups. You can copy files to and from it on the web page. |
| 🔌 **Act as a coder's cable** | For homebrew developers: upload programs (dcload), the KallistiOS console, serial games. |
| 🖧 **Act as a network adapter** | For homebrew and patched games that use the W5500 network chip. |
| 📱 **Web page** | Status, Wi-Fi setup, settings and logs, from any phone or computer on your network. |
| ⬆️ **Updates from the page** | Both boards update from GitHub with one button, no cables or buttons. |
| 🔍 **Traffic log** | Records everything the Dreamcast sends and receives, for finding problems (opens in Wireshark). |
| ☁️ **Save backups** *(testing)* | Keeps your VMU saves in the box and copies them to your own cloud folder (Google Drive or WebDAV). |

You don't have to build everything: the cable works on its own with a DreamPi or a computer, and
the extras (SD card slot, USB modem, wired Ethernet: a W5500 module or a USB Ethernet adapter) are optional.

## What works today

| | Status |
|---|---|
| Online over the serial port (Wi-Fi, DNS, VPN, DCNow!) | ✅ tried with a Dreamcast: Quake III Arena, Unreal Tournament, Alien Front Online. Serial calls are clean at every speed up to 781250 baud; at the Dreamcast's fastest, 1562500, some data towards the Dreamcast is still lost |
| Online with the Dreamcast's modem (USB modem in the box) | 🟡 connects (4x4 Evolution reaches its server); more games being tested |
| W5500 network | 🟡 works (Quake III online, ~600 KB/s at most); a few percent of packets towards the Dreamcast are still lost, being worked on |
| SD card, updates from the page | 🟡 working in tests, still being checked |
| Broadband Adapter, wired ports (W5500 module, USB Ethernet adapter), DCNet, Netlink, save backups | ⚪ written, not tried on hardware yet |

The full list, game by game: [docs/STATUS.md](docs/STATUS.md).

## Getting started

1. **Read the [guide](docs/GUIDE.md).** It explains, in plain words, what to buy, how to wire
   and solder the boards, and how to set them up. There are three builds to choose from:
   the cable alone (with a DreamPi or computer), the box alone, or both stacked.
2. **Download the firmware** from the [releases page](https://github.com/blaskkaffe/DC-PicoLink/releases)
   and put it on the boards (the guide shows how; you only need a USB cable the first time).
   Two files: `dc-picolink-<version>-rp2040.uf2` for the cable and `dc-picolink-<version>-esp32.bin`
   for the box. The newest test build (every change, not yet a release) is on the
   [ci-binaries](https://github.com/blaskkaffe/DC-PicoLink/tree/ci-binaries) branch; the page's
   update can use it too.
3. **Connect to the box's own Wi-Fi** (`DC-PicoLink-XXXX`), open the page and enter your home Wi-Fi.
4. **Set up the Dreamcast** like for a DreamPi: any user name and password, phone number
   `111-1111`. Then start a game and go online.

## The lights

The colour shows how the Dreamcast is connected: **orange** modem, **green** serial cable,
**blue** W5500, **magenta** Broadband Adapter. Slow blinking means connecting, steady means
online, dim white "breathing" means ready. **Red flashes** mean a problem; the number of flashes
tells which one (see the [guide](docs/GUIDE.md#what-the-lights-mean)).

## Testing it from the Dreamcast

**dccheck** ([tools/dccheck](tools/dccheck/README.md)) is a Dreamcast program that tests the cable
and the box by itself, no computer needed: the serial port at every speed up to 1562500 baud, the
W5500, the modem, the Broadband Adapter, the SD card, switching between them, and how fast each way
is in both directions. Get `dccheck-<version>.cdi` from ci-binaries (`dctest/`); once it runs, it
updates itself through the box. Each test sends its report to the box's page.

For hands-free testing, press **Automatic test run** on the page and start dccheck (an SD loader
that boots it on its own makes it fully hands-free): it runs the test plan from the newest build,
starts a new session log, and the page says when the results are ready to download.

## When something doesn't work

Open the page, switch on the **Traffic log** and try again. Then report it on
[GitHub issues](https://github.com/blaskkaffe/DC-PicoLink/issues) with the first status line (the
firmware version) and the log. Tips: [the guide](docs/GUIDE.md#when-something-doesnt-work).

## More

* [docs/GUIDE.md](docs/GUIDE.md): building and setting up, step by step
* [docs/OVERVIEW.md](docs/OVERVIEW.md): the technical overview (full pinout, IP plan, DreamPi add-on, building from source)
* [docs/STATUS.md](docs/STATUS.md): what is tested · [docs/ROADMAP.md](docs/ROADMAP.md): what's next
* [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), [docs/REFERENCE.md](docs/REFERENCE.md): how it works inside
* [hardware/](hardware): wiring, the SD slot, the ESP32 · [esp32/](esp32) and [firmware/](firmware): the code

## Thanks and license

Built on the work of [DreamPi](https://github.com/Kazade/dreampi) (Kazade and contributors),
[Netlink](https://github.com/eaudunord/Netlink) (eaudunord), DCNet (flyinghead), Dreamcast Live
(Shuouma; the VPN profiles are used with their okay), the Raspberry Pi Pico SDK, ESP-IDF and
KallistiOS. The settings page looks like [DC99](https://dc99.net/app) (enfilade), with his okay. Details: [docs/OVERVIEW.md](docs/OVERVIEW.md#credits-and-licenses).

MIT license, see [LICENSE](LICENSE).
