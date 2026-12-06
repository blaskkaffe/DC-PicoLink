# What the Dreamcast expects (fact-checked)

Each item gives what was checked, where it comes from, and what it means for
this project. DreamPi's source code (github.com/Kazade/dreampi) was read
directly; other items come from community documentation.

## The modem

| Fact | Source | Consequence |
| --- | --- | --- |
| European, Australian and early Japanese consoles shipped a 33.6 kbit/s modem; North American and later Japanese ones a 56 kbit/s modem | Wikipedia "Dreamcast online functionality"; Sega Retro | A PAL console (Sweden) has the 33.6k modem: **V.34 is its top speed** |
| The chipset is Rockwell/Conexant: RP336LD (33.6k) or RP56LD (56k) | chromagi.com Dreamcast hardware pages; NetBSD port-dreamcast list | A standard Conexant data pump: V.34, V.32bis, V.22bis, V.8, V.42/V.42bis. 56k (V.90) needs a digital line on the other end, so it is never used here |
| Modem model "A" can take power from the console; model "B" depends on line power | Wikipedia (marked citation needed) | Our feed supplies loop current either way; model B needs it to work at all |
| With DreamPi, games report 33600/33600/V42BIS | dreamcast-talk.com (WSB 2K2 test thread) | Against a real modem the Dreamcast negotiates **V.34 + V.42 error correction + V.42bis compression**. This project does not do V.42 yet (see below) |

## The line

| Fact | Source | Consequence |
| --- | --- | --- |
| A line voltage inducer is required whatever modem model; without it the console reports "no dial tone" or "no answer" | dreamcastlive.net tutorial and troubleshooting pages | Our loop feed replaces it |
| PAL consoles need a different line voltage inducer; DIY guides use 9 V for NTSC and 18 V (two 9 V batteries) for European use | consolemods.org DreamPi guide; vogons.org | **On-hook line voltage must be at least about 18 V for a PAL console.** Our 24 V feed through the LM317 gives about 21 V on-hook (docs/hardware.md) |
| Some games do not support blind dialling and need a dial tone | pi2dc project notes; DreamPi plays dial-tone.wav | We generate a dial tone; blind answer after 6 s covers games set to blind dial |

## DreamPi's behaviour (read from dreampi.py)

| Behaviour | Consequence |
| --- | --- |
| Modem initialised with `AT&F0` (factory defaults: V.34/V.90 automode, V.42/V.42bis on) | A real DreamPi call is V.34 with error correction and compression |
| Dialled digits are detected in voice mode; it answers (`ATA`) about 8 s after the first digit | The Dreamcast tolerates a long wait before the answer tone; our 2 s digit timeout plus 1 s ringback is well inside that |
| Numbers "0" and "00" are treated as a Saturn NetLink call; anything else is PPP | Not relevant for the Dreamcast; any number works |
| pppd runs with `auth` and a PAP secret that accepts any user and password; `ms-dns` points at itself; proxy ARP | The Dreamcast is asked to log in, and anything is accepted. lwIP cannot accept "anything", so our default asks for no login (standard PPP clients accept that) and `CONFIG_DCM_PPP_REQUIRE_PAP` gives a fixed login as a fallback |
| dnsmasq forwards DNS to 46.101.91.123 and 209.50.50.129 | These are now our default DNS servers (`CONFIG_DCM_DNS_SERVER`, `CONFIG_DCM_DNS_SERVER2`) |
| NAT plus port forwarding rules for some games | Our ESP32-S3 uses lwIP NAPT; port forwarding for peer-to-peer games is not implemented yet |

## How modems behave, re-checked against references

- **V.22bis, V.32bis tables and V.8 framing:** verified against spandsp's
  implementations (docs/spec-verify.md lists what was verified and what is
  still from memory).
- **V.34 INFO frames:** layout, bit order and CRC verified against spandsp;
  the CRC routine is checked bit-exact against spandsp's own code in
  `make oracle`.
- **Automode:** a V.25 answer tone without phase reversals followed by V.32
  AC is how answering modems offer V.32bis with V.22bis fallback; a V.8
  caller hearing plain ANS skips V.8. Unchanged.

## Gap found: V.42 error correction

The Dreamcast will try V.42 at the start of the data phase. When the
answering modem does not reply, a caller normally falls back to plain
asynchronous mode after a second or so, unless its init string demands error
correction. Two consequences:

1. **Compatibility risk.** If a game's init string requires error correction,
   that game cannot connect until V.42 exists. This shows up on the first
   hardware test.
2. **Reliability.** Without V.42, line errors reach PPP, which drops the
   damaged frame; TCP retransmits, and UDP game packets are lost. V.42
   retransmits on the modem link itself.

V.42 (LAPM) is therefore planned as Milestone 4, ahead of the less important
V.34 refinements (docs/milestone3-v34-plan.md).
