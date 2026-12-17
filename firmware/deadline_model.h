/* A deadline on the 32-bit microsecond clock (host-compilable).
 *
 * (int32_t)(now - until) < 0 is right only within 35.8 minutes of `until`: later the difference
 * wraps and the deadline is "in the future" again for 35.8 minutes, every 71.6 minutes. The cable's
 * auto-baud hold-off did that: 18 hours after its start the cable did not follow the Dreamcast off
 * 115200 for half an hour at a time (automatic test run, 2026-12-15: every rate but 115200 failed).
 * A deadline here is cleared the first time it is seen past, so it never comes back.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct { uint32_t until; bool on; } dl_t;

static inline void dl_set(dl_t *d, uint32_t now, uint32_t dur) { d->until = now + dur; d->on = true; }
static inline void dl_clear(dl_t *d) { d->on = false; }
/* true while the deadline is ahead; a passed one is cleared (callers must look at least every 35 min
   while it runs, which every loop here does) */
static inline bool dl_ahead(dl_t *d, uint32_t now) {
    if (!d->on) return false;
    if ((int32_t)(now - d->until) < 0) return true;
    d->on = false;
    return false;
}
