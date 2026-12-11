/*
 * PPP frames to the Dreamcast: the header as DreamPi's kernel sends it (host-compilable, used by
 * the ESP32).
 *
 * DreamPi 2.1's patched ppp_async.ko sends a frame's address/control bytes raw (7E FF 03) where
 * stock Linux escapes the control byte (7E FF 7D 23) while the default ACCM is in force, i.e.
 * during LCP (docs: 12-dreampi-spec.md P13, 09-findings). lwIP escapes it the stock way. This
 * rewrites "FF 7D 23" right after a flag into "FF 03", in a byte stream that may be cut anywhere.
 * The FCS is over the unescaped bytes, so it stays right. Nothing else in a frame is touched.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

enum { PPO_MID = 0, PPO_FLAG, PPO_FF, PPO_FF7D };

typedef struct {
    uint8_t st;          /* where in the frame start we are */
    uint32_t rewritten;  /* headers sent raw (for the status line) */
} pppout_t;

static inline void pppout_init(pppout_t *s) { s->st = PPO_MID; s->rewritten = 0; }

/* in -> out; out must hold n + 2 bytes (up to two bytes held from the last call come out first).
   Returns the bytes written to out. */
static inline size_t pppout_run(pppout_t *s, const uint8_t *in, size_t n, uint8_t *out) {
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = in[i];
        if (c == 0x7E) {                                     /* a flag: give back what was held */
            if (s->st == PPO_FF) out[o++] = 0xFF;
            else if (s->st == PPO_FF7D) { out[o++] = 0xFF; out[o++] = 0x7D; }
            out[o++] = c; s->st = PPO_FLAG;
            continue;
        }
        switch (s->st) {
        case PPO_FLAG:
            if (c == 0xFF) s->st = PPO_FF;                   /* hold it */
            else { out[o++] = c; s->st = PPO_MID; }
            break;
        case PPO_FF:
            if (c == 0x7D) s->st = PPO_FF7D;                 /* hold it too */
            else { out[o++] = 0xFF; out[o++] = c; s->st = PPO_MID; }
            break;
        case PPO_FF7D:
            out[o++] = 0xFF;
            if (c == 0x23) { out[o++] = 0x03; s->rewritten++; }
            else { out[o++] = 0x7D; out[o++] = c; }
            s->st = PPO_MID;
            break;
        default:
            out[o++] = c;
        }
    }
    return o;
}
