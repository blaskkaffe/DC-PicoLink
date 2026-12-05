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

## Games

Every Dreamcast game known to go online, to report results against. The list, each game's server
status and how the game itself connects come from [Dreamcast Live's games page](http://www.dreamcastlive.net/games.html)
(checked 2026-12-05); regions from [Wikipedia's list of Dreamcast online games](https://en.wikipedia.org/wiki/List_of_Dreamcast_online_games).

* **Server:** *online* = a revival server runs; *in progress* = being brought back; *no server* =
  nothing to connect to yet (those rows are "–": nothing to test).
* **Connects by:** what the game supports. *Modem* games can use the serial cable or the USB
  modem; *BBA* games the BBA socket (the ESP32's W5500 module). Retail games don't know the W5500:
  "–" there unless a patched version exists.
* **DreamPi + cable:** the RP2040 cable on a DreamPi (serial or W5500, written in the cell).
* To report a game: the game, the column, ✅ / ❌, and the cable's first status line.

### Games with online multiplayer

| Game | Region | Server | Connects by | Serial (stack) | USB modem | BBA | W5500 (stack) | DreamPi + cable |
|---|---|---|---|---|---|---|---|---|
| 4x4 Evolution | NA | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Aero Dancing F (Todoroki Tsubasa no Hatsu Hikō) | JP | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Aero Dancing i | JP | online | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Aero Dancing i: Jikai Saku Made Matemasen | JP | online | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Alien Front Online | NA | online | modem | 🔧 | ⬜ | – | – | 🔶 serial |
| Bomberman Online | NA | online | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Capcom vs. SNK | JP NA EU | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Capcom vs. SNK Pro | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Capcom vs. SNK 2 | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| ChuChu Rocket! | JP NA EU | online | modem | 🔧 | ⬜ | – | – | ⬜ |
| Culdcept II | JP | online | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Cyber Troopers Virtual-On Oratorio Tangram | JP NA | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Daytona USA (2001) | JP NA EU | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Dee Dee Planet (prototype) | JP | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Driving Strikers | NA EU | online | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| F355 Challenge (online time trial) | JP NA EU | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Frame Gride | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Golf Shiyouyo 2: The New Challenge | JP | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Gundam Battle Online | JP | no server | modem | – | – | – | – | – |
| Guru Guru Onsen | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Guru Guru Onsen 2 | JP | in progress | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Guru Guru Onsen 3 | JP | in progress | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Guru Guru Onsen BB | JP | in progress | BBA | – | – | ⬜ | – | ⬜ |
| Hanagumi Taisen Columns 2 | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Heavy Metal: Geomatrix | JP NA EU | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Hundred Swords | JP | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Internet Game Pack (prototype) | NA | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| JoJo's Bizarre Adventure (For Matching Service) | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Kitahei Gold | JP | no server | modem | – | – | – | – | – |
| Marvel vs. Capcom 2 | JP NA EU | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Maximum Pool | NA | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Mobile Suit Gundam: Federation vs. Zeon DX | JP | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Monaco Grand Prix Online | EU | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| NBA 2K1 | JP NA | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| NBA 2K2 | JP NA EU | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| NCAA College Football 2K2 | NA | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Net de Para: Nekosogi Paradise | JP | no server | modem | – | – | – | – | – |
| Net Versus: Chess | JP | no server | modem | – | – | – | – | – |
| Net Versus: Hanafuda | JP | no server | modem | – | – | – | – | – |
| Net Versus: Igo | JP | no server | modem | – | – | – | – | – |
| Net Versus: Mahjong | JP | no server | modem | – | – | – | – | – |
| Net Versus: Renju Gomoku Narabe | JP | no server | modem | – | – | – | – | – |
| Net Versus: Reversi | JP | no server | modem | – | – | – | – | – |
| Net Versus: Shogi | JP | no server | modem | – | – | – | – | – |
| Netto de Tennis | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Nettou Golf | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| The Next Tetris: On-line Edition | NA EU | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| NFL 2K1 | NA | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| NFL 2K2 | NA | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Nippon Pro Mahjong Renmei Dankurai Nintei | JP | no server | modem | – | – | – | – | – |
| Ooga Booga | NA | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Outtrigger | JP NA EU | online | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| PBA Tour Bowling 2001 (prototype) | NA | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Phantasy Star Online (Ver. 1 and Ver. 2) | JP NA EU | online | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Planet Ring | EU | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| POD: Speedzone | NA EU | online | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Power Smash (Virtua Tennis, Japanese online) | JP | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Power Stone 2 | JP NA EU | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Pro Yakyuu Team de Asobou NET! | JP | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Project Justice (Rival Schools 2) | JP NA EU | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Propeller Arena (prototype) | NA | online | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Quake III Arena | NA EU | online | modem, BBA | ✅ | ⬜ | ⬜ | 🔶 | ✅ W5500, 🔶 serial |
| QuakeWorld (prototype) | NA | in progress | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Rune Jade | NA | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Sakura Taisen Online: Paris no Nagai Hibi | JP | in progress | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Sakura Taisen Online: Teito no Yuugana Hibi | JP | in progress | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Sega Rally 2 | JP NA EU | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Sega Swirl | JP NA EU | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Sega Tetris | JP | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Spawn: In the Demon's Hand | JP NA EU | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Speed Devils Online Racing | NA EU | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| StarLancer | NA EU | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Street Fighter III: 3rd Strike | JP NA EU | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Street Fighter Zero 3 (For Matching Service) | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Super Puzzle Fighter II X (For Matching Service) | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Super Street Fighter II X (For Matching Service) | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Taisen Net Gimmick: Capcom & Psikyo All Stars | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Tech Romancer (For Matching Service) | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Toukon Retsuden 4 | JP | no server | modem | – | – | – | – | – |
| Toy Racer | EU | online | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Treasure Strike | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| Unreal Tournament | NA EU | in progress | modem, BBA | ✅ | ⬜ | ⬜ | ✅ | 🔶 W5500 |
| Vampire Chronicle (For Matching Service) | JP | in progress | modem | ⬜ | ⬜ | – | – | ⬜ |
| World Series Baseball 2K2 | JP NA | online | modem | ⬜ | ⬜ | – | – | ⬜ |
| Worms World Party | NA EU | online | modem | ⬜ | ⬜ | – | – | ⬜ |

### Homebrew, patched versions and test programs

| Game | Region | Server | Connects by | Serial (stack) | USB modem | BBA | W5500 (stack) | DreamPi + cable |
|---|---|---|---|---|---|---|---|---|
| ClassiCube (homebrew) | – | online | modem, BBA | ⬜ | ⬜ | ⬜ | – | ⬜ |
| Quake (as reported; which port is not recorded) | – | – | modem | ✅ | ⬜ | – | – | ⬜ |
| Quake III Arena, 6/8-player mod | – | online | modem, BBA | ✅ | ⬜ | ⬜ | – | ✅ W5500 |
| RuneScape (homebrew) | – | online | W5500 | – | – | – | ⬜ | ✅ W5500 |
| DreamKarts (homebrew) | – | online | W5500 | – | – | – | ⬜ | ✅ W5500 |
| JaderFox network tester | – | – | W5500 | – | – | – | ⬜ | ✅ W5500 |
| openMenu online player lists | – | – | W5500 | 🔧 | – | – | 🔶 | ⬜ |
| dccheck (this project's test disc) | – | – | W5500 | ✅ | – | – | ✅ | ⬜ |
| PowerSmash with DC99's BBA Link patch | – | online | BBA (patched) | – | – | ⬜ | ⬜ | ⬜ |
| Sega Tetris with DC99's BBA Link patch | – | online | BBA (patched) | – | – | ⬜ | ⬜ | ⬜ |

### Games with other online features (leaderboards, downloads, chat)

These go online over the modem only.

| Game | What is online | Server | Serial (stack) | USB modem | DreamPi + cable |
|---|---|---|---|---|---|
| Cool Cool Toon | – | online | ⬜ | ⬜ | ⬜ |
| Cosmic Smash | – | online | ⬜ | ⬜ | ⬜ |
| Crazy Taxi 2 | – | online | ⬜ | ⬜ | ⬜ |
| Derby Tsuku 2 | Leaderboards | no server | – | – | – |
| Floigan Bros. Episode 1 | Chat, downloads | online | ⬜ | ⬜ | ⬜ |
| Jet Grind Radio / Jet Set Radio | Leaderboards, downloads | online | ⬜ | ⬜ | ⬜ |
| Metropolis Street Racer | Leaderboards, downloads | online | ⬜ | ⬜ | ⬜ |
| Monkey Ball | – | online | ⬜ | ⬜ | ⬜ |
| Rayman 2 | Downloads | online | ⬜ | ⬜ | ⬜ |
| Samba de Amigo | Leaderboards, downloads | online | ⬜ | ⬜ | ⬜ |
| San Francisco Rush 2049 | Leaderboards, downloads | online | ⬜ | ⬜ | ⬜ |
| Sega GT | Leaderboards | online | ⬜ | ⬜ | ⬜ |
| Sega Marine Fishing | Leaderboards, messages | online | ⬜ | ⬜ | ⬜ |
| Shenmue Passport | – | online | ⬜ | ⬜ | ⬜ |
| Sonic Adventure | Leaderboards, downloads | online | ⬜ | ⬜ | ⬜ |
| Sonic Adventure 2 | Downloads | online | ⬜ | ⬜ | ⬜ |
| Star Wars Episode I: Racer | Leaderboards | online | ⬜ | ⬜ | ⬜ |
| Tokyo Xtreme Racer 2 | Leaderboards, downloads | no server | – | – | – |
| Vanishing Point | Leaderboards | online | ⬜ | ⬜ | ⬜ |
| Virtua Athlete 2000 | Leaderboards | no server | – | – | – |
| World Neverland Plus | Chat, mail, downloads | no server | – | – | – |
| World Neverland 2 Plus | Chat, mail, downloads | no server | – | – | – |


Notes:
* **Quake III, W5500 (stack):** tried in November: it reached no servers (the master's name
  resolved to a wrong address at home; DNS now falls back to TCP when a router answers port 53
  itself). No result since those fixes. dccheck's Quake III master check over W5500 still fails
  to look up `master.id-q3a.games.sega.net`; the next log has the DNS answer that shows why. Serial (DreamPi):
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
