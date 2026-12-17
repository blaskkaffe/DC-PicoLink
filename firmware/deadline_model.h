/* A deadline on the 32-bit microsecond clock (host-compilable).
 *
 * (int32_t)(now - until) < 0 is right only within 35.8 minutes of `until`: later the difference
 * wraps and the deadline is "in the future" again for 35.8 minutes, every 71.6 minutes. The cable's
 * auto-baud hold-off did that: it is set at power-up and first looked at when the Dreamcast goes to
 * serial, so a dccheck started 36-72 minutes after power-up could not change speed at all (every rate
 * but 115200 failed: 2026-12-15 at 18 h, and 2026-12-17 at 53 min, with 0.5.0.13's version of this file,
 * which cleared a passed deadline only when it was looked at in time).
 * Now it measures the time since it was set (unsigned, right for 71.6 minutes) and is cleared the
 * first time it is seen past: a deadline looked at late is past, however late, except in a window as
 * long as itself once every 71.6 minutes, and only if nothing looked at it before.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct { uint32_t start, dur; bool on; } dl_t;

static inline void dl_set(dl_t *d, uint32_t now, uint32_t dur) { d->start = now; d->dur = dur; d->on = true; }
static inline void dl_clear(dl_t *d) { d->on = false; }
/* true while the deadline is ahead; a passed one is cleared */
static inline bool dl_ahead(dl_t *d, uint32_t now) {
    if (!d->on) return false;
    if (now - d->start < d->dur) return true;
    d->on = false;
    return false;
}
