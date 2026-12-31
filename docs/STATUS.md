# Test status

What has been tried on real hardware, function by function and game by game. Results come from
owners' reports; anything not marked here is only tested on a computer so far. Last updated
2026-12-05.

**Report a result:** the game or function, the connection, whether it worked, and the cable's
first status line (it carries the firmware version). The step-by-step checklist is
[TESTING.md](TESTING.md).

| ✅ | 🔶 | 🔧 | ❌ | 🧪 | *(empty)* | — |
|:-:|:-:|:-:|:-:|:-:|:-:|:-:|
| works | partly / open problem | fixed, **retest** | does not work | built, not tried on hardware | not tested yet | not possible |

**Stack** = the RP2040 cable with the ESP32 (so far tried as two boards on a breadboard).
**DreamPi** = the RP2040 cable on a Raspberry Pi running DreamPi.

## Contents

* [Results so far](#results-so-far)
* [Functions](#functions)
* [Games](#games)
* [Notes](#notes)
* [To do](#to-do)

## Results so far

| Game / program | Serial | USB modem | BBA | W5500 | DreamPi |
|---|:-:|:-:|:-:|:-:|:-:|
| Alien Front Online | ✅ |  | — | — | 🔶 serial |
| ChuChu Rocket! | 🔧 |  | — | — |  |
| Quake III Arena | ✅ | ✅ |  | ✅ | ✅ W5500<br>🔶 serial |
| Unreal Tournament | ✅ |  |  | ✅ | 🔶 W5500 |
| Quake III Arena, 6/8-player mod | ✅ |  |  |  | ✅ W5500 |
| RuneScape (homebrew) | — | — | — |  | ✅ W5500 |
| DreamKarts (homebrew) | — | — | — |  | ✅ W5500 |
| JaderFox network tester | — | — | — |  | ✅ W5500 |
| openMenu online player lists | 🔧 |  | — | 🔶 |  |
| dccheck (this project's test disc) | ✅ |  | — | ✅ |  |

Serial, USB modem, BBA and W5500 are on the stack; the DreamPi column says which way the cable was used. W5500 results for retail games (Quake III Arena, Unreal Tournament) are with their W5500-patched versions.

## Functions

**Boards and power**

| Function | Stack | DreamPi | Notes |
|---|:-:|:-:|---|
| Link between the boards (SPI), self-test | ✅ | — | breadboard build |
| Soldered stack | 🧪 | — |  |
| Power from the Dreamcast's serial port | ✅ | — | pin 1 through a Schottky diode, no fuse; with SD reader and USB modem |
| One RP2040 firmware for the Zero and the Pico | 🧪 | 🧪 | on a Pico the status line says "power sense off (a Pico…)" |
| LEDs: colours and patterns, both boards in step | 🧪 | — |  |

**ESP32: Wi-Fi and web page**

| Function | Stack | DreamPi | Notes |
|---|:-:|:-:|---|
| Wi-Fi, setup network, web page | ✅ | — | Wi-Fi and Update now in windows from the top bar |
| Extra memory (PSRAM) found | ✅ | — | 2048 KB |
| ESP32 update from the page | ✅ | — | now one `-esp32.bin` file: check the settings stay |
| Cable update from the page | 🧪 | — | now over the stack's pins too, no BOOTSEL |
| Traffic log: page, Wireshark file, SD card | 🔶 | — | on the page: works; the card file and a call not tried yet |
| Online update from GitHub, update note | 🧪 | — | releases or test builds |
| The page on https:// | 🧪 | — | the box's own certificate: the browser warns once |
| Crash report kept over a restart | ✅ | — |  |
| No crash when openMenu starts on W5500 | 🔧 | — | a task ran out of stack; given more |

**Serial cable**

| Function | Stack | DreamPi | Notes |
|---|:-:|:-:|---|
| Modem emulation and PPP (serial games) | ✅ | ✅ | DreamPi: through Netlink |
| dcload / dc-tool-ser, 115200 and 1.5 Mbaud |  | ✅ |  |
| KOS console |  | ✅ |  |
| Serial at 57600 baud | ❌ |  | low priority |
| Packet queue for game packets | 🔶 | — | off for now: games work without it |

**W5500 emulation**

| Function | Stack | DreamPi | Notes |
|---|:-:|:-:|---|
| W5500 network: DHCP, DNS, NAT | ✅ | ✅ |  |

**SD card**

| Function | Stack | DreamPi | Notes |
|---|:-:|:-:|---|
| SD card from DreamPi's image | — | ✅ | KOS SD driver |
| SD card reader on the cable | 🔶 |  | reads right after a write still fail; the "SD reads:" status line measures why |
| SD card files on the web page | 🔶 | — | the list works; upload and download not tried |

**Internet services**

| Function | Stack | DreamPi | Notes |
|---|:-:|:-:|---|
| DNS (DreamPi's list, revival DNS) | ✅ | — |  |
| Dreamcast Live VPN | ✅ |  | DreamPi: the add-on's `dcusb0-vpn` |
| UPnP port forwarding | ✅ | — |  |
| DCNow! reporting | ✅ | 🔶 | DreamPi: for the W5500, being tested |
| Dreamcast on its own home address (.98) | ✅ |  |  |
| DCNet (network switch): modem, serial, W5500, BBA | 🧪 | — | W5500 and BBA games need DHCP for it |
| Netlink (direct dial, matchmaking, XBAND) | 🧪 | — | USB modem only |
| Any network's fixed address, every DNS answered | 🧪 | — | for BBA settings saved elsewhere |
| DreamPi BBA Link answer | 🧪 | — | DC99-patched BBA games |

**USB modem and BBA**

| Function | Stack | DreamPi | Notes |
|---|:-:|:-:|---|
| USB voice modem | ✅ | — | Quake III Arena |
| Wired port as the BBA socket (W5500 module or USB Ethernet adapter) | 🧪 | — | USB adapter: written, not on hardware yet |
| Wired port as wired Internet (W5500 module or USB Ethernet adapter) | 🧪 | — | USB adapter: written, not on hardware yet |
| Both wired ports at once (one the BBA socket, the other the Internet) | 🧪 | — | written, not on hardware yet |

**Test programs and openMenu**

| Function | Stack | DreamPi | Notes |
|---|:-:|:-:|---|
| dccheck tests | ✅ |  | two checks fixed (Dec 2026): DNS name, modem without a USB modem |
| dctest |  |  |  |
| openMenu online over W5500 | 🔶 |  | connected once |
| openMenu serial after W5500 | 🔧 |  | fixed in openMenu |
| openMenu settings and saves on the SD card |  | 🔶 | openMenu 1.7.1 didn't find the card |

## Games

Every Dreamcast game known to go online, with a column per way of connecting.
The game list, server status and each game's own connection come from
[Dreamcast Live's games page](http://www.dreamcastlive.net/games.html); regions from
[Wikipedia](https://en.wikipedia.org/wiki/List_of_Dreamcast_online_games) (both checked 2026-12-05).

* **Serial / USB modem:** for games that use the modem. **BBA:** games with Broadband Adapter
  support, through the box's wired port (the W5500 module or a USB Ethernet adapter). **W5500:** only W5500-patched versions of games and
  homebrew that supports the W5500; for a retail game a ✅ there means its W5500-patched version.
* "—" means the game can't connect that way, or has no server to connect to.

### Multiplayer games

43 with a server online, 30 in progress, 12 with no server yet.

**Revival server online** (43 games)

| Game | Region | Serial | USB modem | BBA | W5500 | DreamPi |
|---|---|:-:|:-:|:-:|:-:|:-:|
| 4x4 Evolution | NA |  |  | — | — |  |
| Aero Dancing F (Todoroki Tsubasa no Hatsu Hikō) | JP |  |  | — | — |  |
| Aero Dancing i | JP |  |  |  | — |  |
| Aero Dancing i: Jikai Saku Made Matemasen | JP |  |  |  | — |  |
| Alien Front Online | NA | ✅ |  | — | — | 🔶 serial |
| Bomberman Online | NA |  |  |  | — |  |
| ChuChu Rocket! | JP · NA · EU | 🔧 |  | — | — |  |
| Culdcept II | JP |  |  |  | — |  |
| Daytona USA (2001) | JP · NA · EU |  |  | — | — |  |
| Dee Dee Planet (prototype) | JP |  |  | — | — |  |
| Driving Strikers | NA · EU |  |  |  | — |  |
| F355 Challenge (online time trial) | JP · NA · EU |  |  | — | — |  |
| Golf Shiyouyo 2: The New Challenge | JP |  |  | — | — |  |
| Hundred Swords | JP |  |  | — | — |  |
| Internet Game Pack (prototype) | NA |  |  | — | — |  |
| Maximum Pool | NA |  |  | — | — |  |
| Mobile Suit Gundam: Federation vs. Zeon DX | JP |  |  | — | — |  |
| Monaco Grand Prix Online | EU |  |  | — | — |  |
| NBA 2K1 | JP · NA |  |  | — | — |  |
| NBA 2K2 | JP · NA · EU |  |  | — | — |  |
| NCAA College Football 2K2 | NA |  |  | — | — |  |
| The Next Tetris: On-line Edition | NA · EU |  |  | — | — |  |
| NFL 2K1 | NA |  |  | — | — |  |
| NFL 2K2 | NA |  |  | — | — |  |
| Ooga Booga | NA |  |  | — | — |  |
| Outtrigger | JP · NA · EU |  |  |  | — |  |
| PBA Tour Bowling 2001 (prototype) | NA |  |  | — | — |  |
| Phantasy Star Online (Ver. 1 and Ver. 2) | JP · NA · EU |  |  |  | — |  |
| Planet Ring | EU |  |  | — | — |  |
| POD: Speedzone | NA · EU |  |  |  | — |  |
| Power Smash (Virtua Tennis, Japanese online) | JP |  |  | — | — |  |
| Pro Yakyuu Team de Asobou NET! | JP |  |  | — | — |  |
| Propeller Arena (prototype) | NA |  |  |  | — |  |
| Quake III Arena | NA · EU | ✅ | ✅ |  | ✅ | ✅ W5500<br>🔶 serial |
| Rune Jade | NA |  |  | — | — |  |
| Sega Rally 2 | JP · NA · EU |  |  | — | — |  |
| Sega Swirl | JP · NA · EU |  |  | — | — |  |
| Sega Tetris | JP |  |  | — | — |  |
| Speed Devils Online Racing | NA · EU |  |  | — | — |  |
| StarLancer | NA · EU |  |  | — | — |  |
| Toy Racer | EU |  |  |  | — |  |
| World Series Baseball 2K2 | JP · NA |  |  | — | — |  |
| Worms World Party | NA · EU |  |  | — | — |  |

<details>
<summary><b>Revival in progress</b> (30 games)</summary>

| Game | Region | Serial | USB modem | BBA | W5500 | DreamPi |
|---|---|:-:|:-:|:-:|:-:|:-:|
| Capcom vs. SNK | JP · NA · EU |  |  | — | — |  |
| Capcom vs. SNK Pro | JP |  |  | — | — |  |
| Capcom vs. SNK 2 | JP |  |  | — | — |  |
| Cyber Troopers Virtual-On Oratorio Tangram | JP · NA |  |  | — | — |  |
| Frame Gride | JP |  |  | — | — |  |
| Guru Guru Onsen | JP |  |  | — | — |  |
| Guru Guru Onsen 2 | JP |  |  |  | — |  |
| Guru Guru Onsen 3 | JP |  |  |  | — |  |
| Guru Guru Onsen BB | JP | — | — |  | — |  |
| Hanagumi Taisen Columns 2 | JP |  |  | — | — |  |
| Heavy Metal: Geomatrix | JP · NA · EU |  |  | — | — |  |
| JoJo's Bizarre Adventure (For Matching Service) | JP |  |  | — | — |  |
| Marvel vs. Capcom 2 | JP · NA · EU |  |  | — | — |  |
| Netto de Tennis | JP |  |  | — | — |  |
| Nettou Golf | JP |  |  | — | — |  |
| Power Stone 2 | JP · NA · EU |  |  | — | — |  |
| Project Justice (Rival Schools 2) | JP · NA · EU |  |  | — | — |  |
| QuakeWorld (prototype) | NA |  |  |  | — |  |
| Sakura Taisen Online: Paris no Nagai Hibi | JP |  |  |  | — |  |
| Sakura Taisen Online: Teito no Yuugana Hibi | JP |  |  |  | — |  |
| Spawn: In the Demon's Hand | JP · NA · EU |  |  | — | — |  |
| Street Fighter III: 3rd Strike | JP · NA · EU |  |  | — | — |  |
| Street Fighter Zero 3 (For Matching Service) | JP |  |  | — | — |  |
| Super Puzzle Fighter II X (For Matching Service) | JP |  |  | — | — |  |
| Super Street Fighter II X (For Matching Service) | JP |  |  | — | — |  |
| Taisen Net Gimmick: Capcom & Psikyo All Stars | JP |  |  | — | — |  |
| Tech Romancer (For Matching Service) | JP |  |  | — | — |  |
| Treasure Strike | JP |  |  | — | — |  |
| Unreal Tournament | NA · EU | ✅ |  |  | ✅ | 🔶 W5500 |
| Vampire Chronicle (For Matching Service) | JP |  |  | — | — |  |

</details>

<details>
<summary><b>No server yet</b> (12 games)</summary>

| Game | Region | Serial | USB modem | BBA | W5500 | DreamPi |
|---|---|:-:|:-:|:-:|:-:|:-:|
| Gundam Battle Online | JP | — | — | — | — | — |
| Kitahei Gold | JP | — | — | — | — | — |
| Net de Para: Nekosogi Paradise | JP | — | — | — | — | — |
| Net Versus: Chess | JP | — | — | — | — | — |
| Net Versus: Hanafuda | JP | — | — | — | — | — |
| Net Versus: Igo | JP | — | — | — | — | — |
| Net Versus: Mahjong | JP | — | — | — | — | — |
| Net Versus: Renju Gomoku Narabe | JP | — | — | — | — | — |
| Net Versus: Reversi | JP | — | — | — | — | — |
| Net Versus: Shogi | JP | — | — | — | — | — |
| Nippon Pro Mahjong Renmei Dankurai Nintei | JP | — | — | — | — | — |
| Toukon Retsuden 4 | JP | — | — | — | — | — |

</details>

### Homebrew, patched versions and test programs

| Program | Serial | USB modem | BBA | W5500 | DreamPi |
|---|:-:|:-:|:-:|:-:|:-:|
| ClassiCube (homebrew) |  |  |  | — |  |
| Quake III Arena, 6/8-player mod | ✅ |  |  |  | ✅ W5500 |
| RuneScape (homebrew) | — | — | — |  | ✅ W5500 |
| DreamKarts (homebrew) | — | — | — |  | ✅ W5500 |
| JaderFox network tester | — | — | — |  | ✅ W5500 |
| openMenu online player lists | 🔧 |  | — | 🔶 |  |
| dccheck (this project's test disc) | ✅ |  | — | ✅ |  |
| PowerSmash with DC99's BBA Link patch | — | — |  |  |  |
| Sega Tetris with DC99's BBA Link patch | — | — |  |  |  |

### Games with other online features

Leaderboards, downloads and chat, over the modem.

<details>
<summary><b>Show the list</b> (22 games)</summary>

| Game | Online feature | Server | Serial | USB modem | DreamPi |
|---|---|---|:-:|:-:|:-:|
| Cool Cool Toon |  | online |  |  |  |
| Cosmic Smash |  | online |  |  |  |
| Crazy Taxi 2 |  | online |  |  |  |
| Derby Tsuku 2 | Leaderboards | none | — | — | — |
| Floigan Bros. Episode 1 | Chat, downloads | online |  |  |  |
| Jet Grind Radio / Jet Set Radio | Leaderboards, downloads | online |  |  |  |
| Metropolis Street Racer | Leaderboards, downloads | online |  |  |  |
| Monkey Ball |  | online |  |  |  |
| Rayman 2 | Downloads | online |  |  |  |
| Samba de Amigo | Leaderboards, downloads | online |  |  |  |
| San Francisco Rush 2049 | Leaderboards, downloads | online |  |  |  |
| Sega GT | Leaderboards | online |  |  |  |
| Sega Marine Fishing | Leaderboards, messages | online |  |  |  |
| Shenmue Passport |  | online |  |  |  |
| Sonic Adventure | Leaderboards, downloads | online |  |  |  |
| Sonic Adventure 2 | Downloads | online |  |  |  |
| Star Wars Episode I: Racer | Leaderboards | online |  |  |  |
| Tokyo Xtreme Racer 2 | Leaderboards, downloads | none | — | — | — |
| Vanishing Point | Leaderboards | online |  |  |  |
| Virtua Athlete 2000 | Leaderboards | none | — | — | — |
| World Neverland Plus | Chat, mail, downloads | none | — | — | — |
| World Neverland 2 Plus | Chat, mail, downloads | none | — | — | — |

</details>

## Notes

| Game | Connection | Note |
|---|---|---|
| Quake III Arena | W5500 (stack) | joined a server and played on DC_MAP02 and DC_MAP07 (Dec 2026) |
| Quake III Arena | Serial (DreamPi) | server list works; map pictures not showing yet |
| Unreal Tournament | W5500 (DreamPi) | the server's address has to be typed in |
| Alien Front Online | Serial (stack) | works (0.5.0.2, 12 Dec 2026: a full match; one in-game network message, cause not yet known: the Wi-Fi watch in 0.5.0.4 will show) |
| Alien Front Online | Serial (DreamPi) | drops while fetching the game information |
| ChuChu Rocket! | Serial (stack) | the ESP32 ran out of memory while dialling; fixed, retest |
| dccheck | all | Dreamcast Live's DNS has no `master.id-q3a.games.sega.net`; dccheck now shows that as information, not a failure |
| openMenu | W5500 (stack) | the ESP32 crashed as openMenu started (a task out of stack); fixed, retest |

## To do

**Testing next** (written, waits for a test run on hardware):

* The automatic test run: W5500 raw read at six MISO settings, 1562500 with KallistiOS's receiver and dccheck's
  own, the modem with dccheck's own dialling.
* Serial above 500k, the W5500's wrong bits, the restarts of the serial SD card.
* **openMenu's Serial VMU on the virtual SD card** (page, *Saves*; off by default): with no card in the slot,
  and its images' copy in the cloud (Google Drive or WebDAV).

**Then:**

* Decide about the serial packet queue (off for now), after serial is tested. It lets game packets pass a
  download on the serial line; with only the game on the line it changes nothing.
* Report the two KallistiOS faults ([upstream/](upstream/README.md)).

**Later:**

* **USB Ethernet adapters, NCM:** adapters and phones that only offer CDC-NCM (some RTL8156
  2.5 GbE adapters, Android USB tethering in NCM mode). CDC-ECM adapters (Realtek RTL8152/8153 and
  their relabels) are written; ASIX adapters (vendor protocol only) are not planned.
* Retest everything marked 🔧, then try the 🧪 rows.
* More: [ROADMAP.md](ROADMAP.md).
