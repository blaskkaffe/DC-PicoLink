/* The W5500 shifter's MISO timing (cable_api.h w5500.miso.delay / .edge), host-compilable.
 *
 * PIO instruction memory is write-only on the RP2040 (INSTR_MEM is WO in the register file; a read
 * gives 0). 0.5.0.16-0.5.0.21 read the loaded instruction back, did not recognise it and returned:
 * the delay and the edge never changed on hardware, though the cable said so. So the program as
 * loaded is kept in RAM (w5m_t.cur) and only written, never read (W5M_WRITE).
 *
 * delay: the two `in pins, 1` that end each clock hold the next bit back by d cycles.
 * fall:  each `out pins, 1` swaps places with the `wait 0 gpio` after it (at the wrap and at bits). */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define W5M_LEN 32
typedef struct { uint16_t cur[W5M_LEN]; uint8_t in1, in2, out1, out2; } w5m_t;   /* cur: as loaded now; the rest: indexes */

static inline bool w5m_is_in(uint16_t v) { return (v & 0xE0FFu) == 0x4001u; }       /* in pins, 1 [any delay] */
static inline bool w5m_is_out(uint16_t v) { return v == 0x6001u; }                  /* out pins, 1 */
static inline bool w5m_is_wait0(uint16_t v) { return (v & 0xFFE0u) == 0x2000u; }    /* wait 0 gpio n */

/* false: the program is not the one these indexes were made for (nothing was written) */
static inline bool w5m_apply(w5m_t *m, uint8_t delay, bool fall, void (*wr)(uint32_t idx, uint16_t v)) {
    const uint8_t in[2] = { m->in1, m->in2 }, out[2] = { m->out1, m->out2 };
    for (int k = 0; k < 2; k++) {
        uint16_t a = m->cur[out[k]], b = m->cur[out[k] + 1];
        if (!w5m_is_in(m->cur[in[k]])) return false;
        if (!(w5m_is_out(a) && w5m_is_wait0(b)) && !(w5m_is_wait0(a) && w5m_is_out(b))) return false;
    }
    for (int k = 0; k < 2; k++) {
        uint16_t v = (uint16_t)((m->cur[in[k]] & ~0x1F00u) | (uint32_t)(delay & 15u) << 8);
        if (v != m->cur[in[k]]) { m->cur[in[k]] = v; wr(in[k], v); }
    }
    for (int k = 0; k < 2; k++) {
        uint32_t i = out[k];
        bool is_fall = w5m_is_wait0(m->cur[i]);
        if (is_fall == fall) continue;
        uint16_t w = m->cur[is_fall ? i : i + 1];
        /* the wait goes in first: for one instruction both slots wait rather than both shift */
        uint32_t iw = fall ? i : i + 1, io = fall ? i + 1 : i;
        m->cur[iw] = w; wr(iw, w);
        m->cur[io] = 0x6001u; wr(io, 0x6001u);
    }
    return true;
}
