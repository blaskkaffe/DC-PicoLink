# Merging into one chip (Option A)

The plan is to merge after Milestone 3 (V.34), when the modem's CPU budget is
known. The code is already split so that the merge moves files instead of
rewriting them.

| Part | Option B (now) | Option A |
| --- | --- | --- |
| `lib/` modem, line controller | RP2350 core 0 | RP2350 core 0, unchanged |
| Audio (PIO I2S + DMA rings) | RP2350 | unchanged |
| Data path | `line_read/line_write` ↔ UART frames | `line_read/line_write` ↔ PPP directly |
| Events | spsc queue → EVENT frames | spsc queue → callback on core 1 |
| Flow control | CREDIT messages | read the FIFO fill level |
| PPP server + routing | ESP32-S3, `netbridge.c` on ESP-IDF lwIP | Pico 2 W core 1, `netbridge.c` on Pico SDK lwIP |
| Wi-Fi | ESP32-S3 | CYW43439 on the Pico 2 W |

## Things to handle during the merge

1. **Keep core 0 interrupt-free.** Initialise CYW43 and lwIP on core 1
   (`pico_cyw43_arch_lwip_threadsafe_background` takes its IRQs on the core
   that calls `cyw43_arch_init`), so Wi-Fi interrupts never land on the DSP
   core.
2. **pppapi → raw API.** The Pico SDK runs lwIP with `NO_SYS=1`, where the
   `pppapi_*` wrappers don't exist. In `netbridge.c`, call `pppos_create`,
   `ppp_listen`, `ppp_close` and `pppos_input` from core 1 inside
   `cyw43_arch_lwip_begin/end`.
3. **NAT.** ESP-IDF's lwIP has NAPT built in; the Pico SDK's stock lwIP does
   not. Either port the NAPT patch, or skip NAT: enable `IP_FORWARD` and add
   a static route on your router (192.168.167.0/24 via the Pico's address).
4. **PicoLink.** The serial, SD and W5500 emulation run on core 1 alongside the
   network stack. The modem keeps to the third PIO block (PIO2: I2S and the
   link UART, 3 state machines), so PicoLink's programs keep PIO0 and PIO1. The Dreamcast uses one network path
   at a time, so the modem and the W5500 emulation never compete for CPU in a
   real session.
5. **Pins.** `firmware/rp2350/src/board.h` is the only place pins are
   defined. It is already mapped onto the RP2350-Zero in PicoLink's zero-stack,
   on the pins PicoLink leaves free (docs/hardware.md §0, checked by
   `sim/test_pinmap.c`).

**The zero-stack merge (no Pico 2 W).** With the RP2350-Zero and the ESP32-S3
SuperMini of PicoLink's stack, the first merge is smaller than Option A: the
RP2350-Zero runs PicoLink's firmware and the modem's core-0 DSP loop, and the
ESP32 runs PicoLink's ESP32 firmware with `netbridge.c` added. The modem's link
messages can then travel as one more channel on PicoLink's SPI link, which frees
GP0/GP1 and GPIO43/44 again.

## Budget

| Resource | Milestone 1 use | Available on RP2350 |
| --- | --- | --- |
| RAM | ~100 KB with V.32bis and V.8 (incl. 8 KB audio rings, 16 KB capture buffer) | 520 KB |
| Core 0 | V.22bis well under 10 %; V.32bis estimated 10–20 % (from operation counts, not measured) | 150 MHz Cortex-M33 + FPU |
| PIO | 3 state machines on PIO2 (I2S, link UART TX and RX) | 12 |
| DMA | 3 channels (audio RX, audio TX, link UART RX) | 16 |

Measure core 0 load on hardware at Milestone 3 (toggle a GPIO around
`line_process` and read the duty cycle with a scope or logic analyser). That
number decides how much fits next to V.34.
