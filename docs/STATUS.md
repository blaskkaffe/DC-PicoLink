# What works: test status

Updated 2026-12-05. These are the results from real hardware so far; everything else is only
tested on a computer. Please report what you try: include the cable's first status line
(firmware version) and the log. The step-by-step checklist is [TESTING.md](TESTING.md).

| Mark | Meaning |
|---|---|
| ✅ | works on real hardware |
| 🔧 | went wrong on hardware, a fix is in the firmware, **retest** |
| 🔶 | work in progress: partly works, or a known problem is open |
| ❌ | tried, does not work |
| 🧪 | written and tested on a computer, **not tried on hardware yet** |
| ⬜ | not tested |
| – | does not apply |

"Stack" is the RP2040 cable with the ESP32 (tried as boards joined by wires on a breadboard; the
soldered stack is not tried yet). "DreamPi" is the RP2040 cable on a Raspberry Pi with DreamPi.

## Functions

| Function | Stack | DreamPi | Notes / what to test |
|---|---|---|---|
| **Boards and link** | | | |
| Powered from the Dreamcast's serial port (pin 1, Schottky diode, no fuse) | ✅ | – | with the SD card reader and a USB modem; current not measured, W5500 module not tried |
| Link between the boards (SPI), self-test | ✅ | – | breadboard build |
| Soldered stack | 🧪 | – | the first soldered one |
| One RP2040 firmware for the Zero and the Pico (Pico found by GP29) | 🧪 | 🧪 | status line on a Pico: "power sense off (a Pico…)" |
| LEDs: colours, blinking, both boards in step | 🧪 | – | the new scheme (README, LEDs) |
| **ESP32: Internet and page** | | | |
| Wi-Fi to the home network, setup network, web page | ✅ | – | |
| Extra memory (PSRAM) found | 🧪 | – | a status line says so |
| ESP32 update from the page | ✅ | – | now with the one `-esp32.bin` file: check the settings stay |
| Cable update from the page (cable on the ESP32's USB) | 🧪 | – | |
| Crash report kept over a restart | 🔧 | – | the header was missing; added |
| **Serial cable** | | | |
| dcload / dc-tool-ser, 115200 and 1.5 Mbaud | ⬜ | ✅ | |
| KOS console | ⬜ | ✅ | |
| Modem emulation + PPP (serial games) | ✅ | ✅ | DreamPi: through Netlink |
| Serial at 57600 baud | ❌ | ⬜ | low priority |
| Packet queue for game packets (UDP first) | 🔶 | – | the test branch runs without it, to compare |
| **W5500 emulation (the cable pretends to be a W5500)** | | | |
| W5500 network: DHCP, DNS, NAT | ✅ | ✅ | |
| **SD card** | | | |
| SD card from DreamPi's image | – | ✅ | KOS SD driver |
| SD card reader on the cable (add-on A) | 🔧 | ⬜ | reads right after a write failed; fixed (busy hold), retest with dccheck |
| SD card files on the web page | 🧪 | – | |
| **Connections the ESP32 makes** | | | |
| DNS (DreamPi's list, revival DNS) | ✅ | – | |
| Dreamcast Live VPN | ✅ | ⬜ | DreamPi: the add-on's `dcusb0-vpn` for the W5500 |
| UPnP port forwarding | ✅ | – | |
| DCNow! reporting, dreampi.local:1998 | ✅ | 🔶 | DreamPi: DCNow! for the W5500 being tested |
| Dreamcast on its own home address (.98) | ✅ | ⬜ | |
| DCNet (`*69`, network switch) | 🧪 | – | |
| Netlink (direct dial, matchmaking, XBAND, Capcom) | 🧪 | – | USB modem only |
| Fixed address of any network, answer every DNS question | 🧪 | – | for BBA settings saved for another setup |
| DreamPi BBA Link answer (DC99-patched BBA games) | 🧪 | – | |
| **USB modem and BBA** | | | |
| USB voice modem on the ESP32 | 🧪 | – | |
| W5500 module: BBA socket (add-on B) | 🧪 | – | |
| W5500 module: wired Internet (add-on B) | 🧪 | – | |
| USB Ethernet adapter | – | – | not written yet ([to do](#to-do)) |
| **Test programs** | | | |
| dccheck (serial, W5500, modem, SD tests) | ✅ | ⬜ | back to its own menu after a test: 🔧 retest |
| dctest | ⬜ | ⬜ | |
| openMenu: online over W5500 | 🔶 | ⬜ | connected once |
| openMenu: serial after W5500 | 🔧 | ⬜ | the cable stayed in W5500 mode; fixed in openMenu, retest |
| openMenu: settings and VMU saves on the SD card | ⬜ | 🔶 | openMenu 1.7.1 didn't find the card |

## Games and programs by connection

Stack = through the ESP32; DreamPi = the cable on a DreamPi. The USB modem and the BBA are on the
ESP32 only.

| Game / program | Serial (stack) | Serial (DreamPi) | W5500 (stack) | W5500 (DreamPi) | USB modem | BBA |
|---|---|---|---|---|---|---|
| Quake III Arena | ✅ | 🔶 | 🔶 | ✅ | ⬜ | ⬜ |
| Quake III, 6/8-player mod | ✅ | ⬜ | ⬜ | ✅ | ⬜ | ⬜ |
| Quake | ✅ | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ |
| Unreal Tournament | ✅ | ⬜ | ✅ | 🔶 | ⬜ | ⬜ |
| Alien Front Online | 🔧 | 🔶 | ⬜ | ⬜ | ⬜ | ⬜ |
| ChuChu Rocket! | 🔧 | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ |
| Worms World Party | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ |
| Phantasy Star Online | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ |
| Daytona USA | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ |
| Planet Ring | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ | ⬜ |
| PowerSmash (BBA Link patch) | – | – | ⬜ | ⬜ | – | ⬜ |
| Sega Tetris (BBA Link patch) | – | – | ⬜ | ⬜ | – | ⬜ |
| RuneScape (homebrew) | – | – | ⬜ | ✅ | – | ⬜ |
| DreamKarts (homebrew) | – | – | ⬜ | ✅ | – | ⬜ |
| JaderFox network tester | – | – | ⬜ | ✅ | – | ⬜ |
| openMenu online player lists | 🔧 | ⬜ | 🔶 | ⬜ | – | ⬜ |
| dccheck | ✅ | ⬜ | ✅ | ⬜ | – | ⬜ |

Notes:
* **Quake III, W5500 (stack):** the console can't look up the master server's name
  (`master.id-q3a.games.sega.net`). The next log has the DNS answer that shows why. Serial (DreamPi):
  the server list works; map pictures still being tested.
* **Unreal Tournament, W5500 (DreamPi):** needs the server's address typed in.
* **Alien Front Online:** stack: the ESP32 crashed during the call (memory); fixed, retest.
  DreamPi: drops while fetching the game information.
* **ChuChu Rocket!:** the ESP32 crashed while dialling (memory); fixed, retest.
* **Serial games** that don't have their own W5500 or BBA version show "–" in those columns.
  A dash under BBA means the game has no BBA version; DC99's BBA Link patches add one to some.

## To do

* **USB Ethernet adapters** on the ESP32's USB socket (CDC-ECM/NCM; Realtek RTL8152/8153 in ECM
  mode) as a wired Internet connection or a BBA socket.
* In-game ping on the web page (on hold).
* Retest everything marked 🔧, then try the 🧪 rows.
* Merge the test branch into `main` and tag a release once the retests pass.
* Bring the packet queue for the serial line back, or decide to leave it out.
* More: [ROADMAP.md](ROADMAP.md).
