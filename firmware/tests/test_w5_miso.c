/* w5_miso_model.h on a PIO whose instruction memory cannot be read (RP2040: INSTR_MEM is write-only, a
   read gives 0). 0.5.0.16-0.5.0.21 read it back, so no delay and no edge ever reached the hardware. */
#include <stdio.h>
#include <string.h>
#include "../w5_miso_model.h"
static uint16_t hw[32]; static int writes, bad, fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
/* never may both slots of a pair shift: that loses a bit of a frame running through */
static void wr(uint32_t i, uint16_t v) {
    hw[i] = v; writes++;
    if (w5m_is_out(hw[14]) && w5m_is_out(hw[15])) bad++;
    if (w5m_is_out(hw[26]) && w5m_is_out(hw[27])) bad++;
}
int main(void) {
    /* the instructions the setter touches, as assembled for GPIO9 (the stack): wrap+2, bits, hdr+2, bits+3 */
    w5m_t m; memset(&m, 0, sizeof m);
    m.in1 = 9; m.in2 = 29; m.out1 = 14; m.out2 = 26;
    uint16_t p[32] = { 0 };
    p[9] = 0x4001; p[29] = 0x4001; p[14] = 0x6001; p[15] = 0x2009; p[26] = 0x6001; p[27] = 0x2009; p[28] = 0x2089;
    memcpy(m.cur, p, sizeof p); memcpy(hw, p, sizeof p);
    CHECK(w5m_apply(&m, 0, false, wr) && writes == 0);                  /* the default: nothing to write */
    CHECK(w5m_apply(&m, 0, true, wr));
    CHECK(hw[14] == 0x2009 && hw[15] == 0x6001 && hw[26] == 0x2009 && hw[27] == 0x6001 && hw[28] == 0x2089);
    CHECK(w5m_apply(&m, 8, true, wr) && hw[9] == 0x4801 && hw[29] == 0x4801 && hw[14] == 0x2009);
    CHECK(w5m_apply(&m, 3, false, wr) && hw[9] == 0x4301 && hw[14] == 0x6001 && hw[15] == 0x2009 && hw[27] == 0x2009);
    CHECK(w5m_apply(&m, 0, false, wr) && !memcmp(hw, p, sizeof p));     /* back: exactly the program as built */
    CHECK(bad == 0);
    /* another program: refused, nothing written */
    m.cur[26] = 0xA042; writes = 0;
    CHECK(!w5m_apply(&m, 5, true, wr) && writes == 0);
    puts(fails ? "FAIL w5_miso" : "PASS w5_miso: the edge and the delay reach a write-only instruction memory, and go back exactly");
    return fails != 0;
}
