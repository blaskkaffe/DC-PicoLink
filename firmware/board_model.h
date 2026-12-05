/* One firmware for the RP2040-Zero and the Raspberry Pi Pico (both wired with the stack's pins).
   The only difference is GP29: the Zero's sense wire, but on a Pico it is not a pin, it is wired
   inside the board to VSYS through a 200k/100k divider (VSYS/3, ~1.6 V, neither high nor low).
   At start the cable reads GP29 with the ADC twice, once with the pad's pull-down and once with
   its pull-up (~50-80 kΩ each):
     Pico (divider, 66.7 kΩ to ~1.6 V):  ~0.6-0.9 V and ~2.3-2.6 V: neither pull wins
     Zero, nothing on GP29:               ~0 V and ~3.3 V: the pull wins both times
     Zero, sense wire, Dreamcast off:     ~0 V and <~0.6 V (10 kΩ to the console's rail)
     Zero, sense wire, Dreamcast on:      >~2.7 V and ~3.3 V
   Only the Pico is in the middle both times; then the sense wire is off (as -DDC_POWER_PIN=-1).
   Host-testable (firmware/tests/test_board.c). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

static inline bool board_gp29_is_vsys_divider(uint16_t pulled_down_mv, uint16_t pulled_up_mv) {
    return pulled_down_mv >= 300 && pulled_down_mv <= 1300 &&
           pulled_up_mv >= 1800 && pulled_up_mv <= 3000 &&
           pulled_up_mv >= pulled_down_mv + 800;
}
