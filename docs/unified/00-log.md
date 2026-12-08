# Unified Dreamcast Ecosystem: work log

Newest first. "Done" is what actually happened; "To do" is what is still open.

## 2026-12-08 (later): `experimental-modem`: V.34 at 2400 baud in the USB modem

**Done**
- V.34 start-up (phases 2–4) and data mode at 2400 baud both ways, 2400–21600 bit/s (`modem/lib/v34.c`, `modem/lib/v34_data.c`); the data path is checked against spandsp's tables.
- Wired into the line controller and the AT layer: `AT+MS=V34[,0,min,max]` turns it on; off by default, so DreamPi and PicoLink keep V.32bis.
- Tested in simulation: loopback 21600 at 40 dB down to 4800 at 15 dB; 30 s byte-exact runs; through the USB/AT path with the PWM/ADC models and the no-hybrid line (16800–19200); linetest's V.34 steps on the virtual bench pass from 2400 to 16800.
- Longer tests found four real faults, now fixed: echo canceller adaptation in data mode, the PWM clipping V.34 peaks, a false S detection on noisy lines, and the INFO receiver's timing hanging after line probing.
- Both RP2350 firmware builds compile with V.34.

**Limits**
- Not run on hardware or against a real modem. The start-up signals were read from the V.34 text without its figures; open items are in `modem/docs/spec-verify.md`.
- 24000–33600 need symbol rates above 2400 baud; no pre-emphasis, power reduction or retrain yet.

**To do**
- On hardware: `tools/linetest.py` with a USB modem as the caller, from V.22 1200 up; then the V.34 steps.
- Higher symbol rates once 2400 baud works against a real modem.

## 2026-12-08: `experimental-modem`: USB modem build (RP2350, no codec)

**Done**
- `modem/firmware/rp2350-usb`: an RP2350 is a USB voice modem (CDC-ACM `cafe:4dc6`) for DreamPi or PicoLink's ESP32 USB host (`sdkconfig.modem`), and drives the Dreamcast's line itself through about 15 parts:
  - PWM out (GP2) through two RC stages; the RP2350's ADC in (GP27).
  - LM317 loop current; one transistor for hook detection (GP0).
  - No codec and no hybrid: the V.32bis echo canceller does the hybrid's work.
- AT layer `modem/lib/atmodem.c` covers the sequences dreampi.py and `esp32/main/usbmodem.c` send; its answers are checked with PicoLink's own `firmware/usbmodem_model.h` parsers.
- Simulated end to end with the PWM/ADC models and the circuit's echo: V.32bis 14400, V.22bis, pulse dialling (`modem/sim/test_usbmodem.c`).
- Pins come from the zero-stack's free ones, for the later step: this RP2350 replaces the stack's RP2040 and also runs serial, W5500 and SD.

**Limits**
- Not run on hardware.
- V.34 is still only V.8 and the INFO frames.
- Calling out (ATD) is not done.
- In the stack, GP0/1/2 and GP27 must not be soldered through to the SuperMini.

## 2026-12-06: `experimental-modem` branch: software modem for the Dreamcast's built-in modem

**Done**
- New self-contained folder `modem/` on branch `experimental-modem` (nothing outside it changes, apart from this entry and a ROADMAP pointer). An RP2350 + WM8731 + line-feed circuit answers the Dreamcast's modem directly: dial tone, DTMF/pulse digits, V.25 answer tone, automode V.32bis (4800–14400) with V.22bis fallback, optional V.8; the bytes go over a framed UART link to an ESP32-S3 PPP server with NAT. Dialled digits are collected but not used for anything (consistent with D-3).
- V.22bis, V.32bis tables, V.8 framing and the V.34 INFO CRC were verified against spandsp (LGPL; used as a reference only, no code copied; `modem/lib/v32bis_tables.h` holds the standard's constellation coordinates).
- Host tests: `cd modem && make test` (V.22bis and V.32bis matrices and stress runs, V.8, V.34 Phase 2, end-to-end calls, capture/replay, a system smoke test with hardware models). RP2350 firmware builds with Pico SDK 2.1.1, ESP32-S3 firmware with ESP-IDF 5.3.2.

**Limits**
- Nothing has run on hardware. Handshake details of V.32bis that could not be verified are listed in `modem/docs/spec-verify.md`.
- V.34 is only at Phase 2 (INFO frames); V.42 error correction is not implemented, and the Dreamcast uses it with real modems (`modem/docs/dreamcast-notes.md`).
- Separate firmware from PicoLink's; merging is planned in `modem/docs/merge-option-a.md`. The pin map (`modem/firmware/rp2350/src/board.h`) targets an RP2350-Zero in place of the zero-stack's RP2040-Zero, on the pins PicoLink leaves free (GP0-2, GP27, pads GP17-25; link to the ESP32 on GP0/GP1 over GPIO43/44, so not together with the stack PCB's W5500); `modem/sim/test_pinmap.c` checks it against PicoLink's map.

**To do**
- Build the hardware in the stages of `modem/docs/hardware-build-plan.md`; capture a Dreamcast call; continue V.34 (tones A/B, line probing) or V.42 first.

## 2026-11-19: `unified` merged into DC-PicoLink `main`; PicoLink documents checked against the code

**Done**
- `unified` merged into `main` (README conflicts resolved: family banner kept above the status warning; `main`'s credits kept, because `main` ports Netlink code and vendors Espressif components).
- PicoLink docs brought in line with the code: ROADMAP (no v0.8/net8f), ARCHITECTURE (models, ESP32 link), REFERENCE (build options, release files, host tests, Pi-side files), esp32/README (files, web API), host/README. `01-feature-inventory.md`: PicoLink section rewritten to the state of `main`.

## 2026-11-03 (late night, 5): the iBlue game id now follows Maple 0x21

**Done**
- DC-iBlueControlMod `unified`: the VMU-block game id (block 200, `iBGI`) is removed. The memory card unit now acknowledges Maple command `0x21` with the 12-byte id (the way openMenu already sends it to VM2-class devices) and applies it as BlueRetro's game id. Rules as Pico2Maple's: `DCBIOS` ignored, empty id = no game, repeats ignored, only letters/digits/`-`/`_`.
- **Found on the way:** openMenu only sends the id to devices whose extended device info (command `0x02`) starts with a known 16-byte marker. The iBlue answered that request with the short normal reply, so openMenu would never have sent anything. The adapter now answers with the full 48-word reply and the marker `iBlueControlMod `; the openMenu fork recognises it (`vm2_api.c`, three small additions).
- **Found on the way:** text on the Maple bus is word-reversed (every 4 bytes); the existing strings in `maple.c` are stored that way. The first draft read the id and sent the marker in the wrong order; fixed, and the host test covers it.
- Host tests: 19 checks for the game id (valid/invalid/repeat/padded/word order), the other host tests still pass (sanitizers on). Docs (`docs/led-and-gameid.md`, `docs/TODO.md`, Kconfig help) updated.
- D-9: patch source and scripts in DC-Pico2Maple are MIT (`patches/composite-toggle/LICENSE`).

**Limits**
- Not built with ESP-IDF (not available here), not run on a console. The extended-info reply is longer than before: worth checking on hardware that the BIOS and games still enumerate the VMU normally. No CRC check on the frame (the existing code has none for writes either).
- The openMenu change is not built (no KallistiOS).

**To do**
- Build the iBlue firmware in CI, flash, start a game from openMenu, check the game id in blueretro.io; check on a console that the VMU still works. The openMenu fork needs a build with the marker.

## 2026-11-03 (late night, 4): Pico2Maple answers

**Done**
- Recorded D-8: iBlue should answer game id like the other adapters; the patched UF2 is shipped in `DC-Pico2Maple` (`firmware/patched/`, checksum identical to the supplied file); the decompilation stays out of the repositories until the upstream author has been heard from.
- Checked who added the VMU-block game id: a Claude session on 2026-10-30 (iBlue commit `c6137bd`, openMenu branch `claude/gameid`). Checked the license question: no license file has ever been in the copy of the upstream repository.

**To do**
- Change the iBlue firmware to answer Maple `0x21` and drop the VMU-block game id (cannot be built here: needs ESP-IDF).
- Choose the patch's license; hear from the upstream author.

## 2026-11-03 (late night, 3): DC-Pico2Maple repo, and a correction

**Done**
- Looked at `blaskkaffe/DC-Pico2Maple`: a copy of the upstream firmware download repo (UF2 files, README, changelog; no source, no LICENSE file).
- **Correction:** I had written that openMenu does not use Maple `0x21`. It does: `vm2_set_id()` sends command 33 with the memory-card function, a 12-byte id and the game name, to VM2, VMU Pro, USB4Maple and Pico2Maple. iBlue is the one that does not follow it. Fixed in `05`, `01` and `02`; the earlier search had a filter that hid the result.
- Added the repo to the family links and put the patch there (see the next entry).

## 2026-11-03 (late night, 2): the owner's Pico2Maple patch

**Done**
- Read the modified firmware (`composite_toggle_patch.zip`): a binary patch of the stock build that toggles a combo receiver between Dreamcast keyboard and mouse with a 3 s hold of the front button. Compared the patched UF2 with the stock images: the differences are exactly the ones its README lists. Added it to `05-pico2maple.md` as `PM-1`.

**Limits**
- Not rebuilt (the build script needs an ARM toolchain at a fixed path), the emulator tests were not re-run, nothing tried on a console. The patched UF2 was not copied anywhere (it contains the upstream firmware).

**To do**
- Decide where the patch lives and whether to patch or fork; check the upstream license.

## 2026-11-03 (late night): Pico2Maple received

**Done**
- Read the decompilation the owner supplied (stock `pico2maple_2026-06-14.uf2`, RP2040 and RP2350) and wrote `05-pico2maple.md`: features (`PM-B1` to `PM-B8`), and how it touches the other repos.
- Main finding: Pico2Maple reads the game id from **Maple command 0x21**, which neither openMenu `unified` nor the iBlue firmware uses (iBlue reads a VMU block). Also: the game id is 12 characters there and in iBlue, and a second SD layout exists for VMU files.

**Limits**
- This is the stock upstream build, not the owner's modified firmware. Function names come from the decompiler's author; nothing was run on hardware. License of the firmware repository not found.

**To do**
- Decide on `0x21` (C-9); check the license.

## 2026-11-03 (night): DreamDash license and openMenu on both networks

**Done**
- D-6: `LICENSE` (MIT) added to DC-DreamDash `unified`, README license section and the shared license overview updated.
- D-5: the openMenu poll reply of DC-DreamDash has a new `CALL dcnow|dcnet` line (the network of the current call, from the hook's state file), beside `NET` (the selected network). Two new tests; the openMenu tests pass. Documented in `docs/openmenu.md` and `docs/hook.md`. **Not run with a real openMenu or call.**

**To do**
- The openMenu side (OM-P11): retry the login with the other network's, show/act when `NET` and `CALL` differ. Cannot be built here (no KallistiOS), so it needs a build environment.
- Confirm on hardware whether DCNET's login also works on DCNow! (openMenu's own header says DreamPi accepts any login on DCNow!).

## 2026-11-03 (evening): decisions applied

**Done**
- Recorded the owner's decisions in `03-decisions.md` (D-1 BlueRetro-wiring firmware as a build of DC-iBlueControlMod, tentative; D-2 new control channel; D-3 no telephone numbers; D-4 docs, cross-linked READMEs and licenses in every `unified`).
- **DC-DreamDash `unified`: telephone-number switching removed.** Deleted the `numbers` module, its tests and the switcher's number actions and hook file; the hook no longer matches digits, answers a busy tone or hangs up by number, it only routes a call to DCNET when DCNET is selected. Docs, README, CLAUDE.md and UI scripts updated, `install.sh` removes an old `numbers.json`. New `tests/test_hook_routing.py`. All 609 unit tests and the UI audit pass off-hardware. **Not run on a real call.**
- Kept on purpose: the Hang up button (restarts DreamPi), the debug log module (it decodes what the modem reports; its wording about "misheard numbers" was changed), and openMenu's fixed connect number (it places the call).
- Updated inventory, vocabulary and this log; copied them to `docs/unified/` in all five repos; added an ecosystem cross-link block and a License section to each README.

**Found while doing it**
- With DCNET selected, openMenu's connect is routed to DCNET and its login can fail (C-2). Needs a decision.
- BlueRetro's artwork in `static/` is CC BY-ND 4.0 (no derivatives) and its hardware is CERN-OHL-P-2.0; software Apache-2.0.
- The openMenu repository is `DC-openMenu-Virtual-Folder-Bundle`, not "DC-openMenu-Wave".

**To do**
1. Decide the open questions in `03-decisions.md`.
2. Design the new control channel (`04-control-channel.md`).
3. Fix the BLE `0x4B` collision (C-1) before more work on DC-DreamDash's iBlue module.
4. Add Pico2maple (`PM-`) when its firmware is pasted.
5. Start taking pieces from the old branches into `unified` one by one, after the channel and vocabulary are settled.

## 2026-11-03 (afternoon): branch survey of all five repos

**Done**
- Fetched every branch and full history (the clones were shallow and single-branch). Confirmed `unified` = baseline in all five repos. Compared every branch to its repo's baseline (commits, diffstat, own docs) and mapped which branches contain which.
- Wrote the feature inventory and the draft vocabulary.

**Limits**
- Pico2maple not covered. The GitHub CLI token in the environment is invalid, so only git history was read (no issues, pull requests or CI results).
- openMenu `dev` (307 commits) was sampled by commit subject and its roadmap/brief, not read diff by diff.
- Hardware claims are quoted from each repo's docs, not tested.
