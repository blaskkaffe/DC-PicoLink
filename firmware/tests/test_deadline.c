/* deadline_model.h: a hold-off set at start must not come back after the 32-bit clock wraps (the
   cable's auto-baud stopped following the Dreamcast for 35.8 minutes in every 71.6, 2026-12-15). */
#include <stdio.h>
#include "../deadline_model.h"
int main(void) {
    int fails = 0;
    dl_t d = { 0 };
    uint32_t now = 1000;
    dl_set(&d, now, 1500000u);
    if (!dl_ahead(&d, now + 1000000u)) fails++;                     /* 1 s later: still held */
    int back = 0;
    for (uint64_t t = 2000000; t < 18ull * 3600 * 1000000; t += 5000000) /* 18 hours, every 5 s */
        back += dl_ahead(&d, (uint32_t)(now + t));
    if (back) fails++;
    /* the old test, for comparison: held again for half of the time */
    uint32_t until = now + 1500000u; int old = 0;
    for (uint64_t t = 2000000; t < 18ull * 3600 * 1000000; t += 5000000) old += (int32_t)((uint32_t)(now + t) - until) < 0;
    /* set at power-up, first looked at much later (the auto-baud hold-off: looked at only once the
       Dreamcast is in serial mode; dccheck 53 min after power-up could not change speed, 2026-12-17) */
    int late = 0, cases = 0;
    for (uint64_t first = 2; first < 18ull * 3600; first += 7) {
        dl_t e = { 0 }; dl_set(&e, 1500000u, 1500000u);
        uint32_t t = (uint32_t)(1500000u + first * 1000000ull);
        if ((first * 1000000ull) % 4294967296ull < 1500000u) continue;   /* the one window as long as itself */
        cases++; late += dl_ahead(&e, t);
        late += dl_ahead(&e, t + 100000u);                              /* and stays past */
    }
    if (late) fails++;
    /* a deadline set again later works again */
    dl_set(&d, 123u, 1000u);
    if (!dl_ahead(&d, 500u) || dl_ahead(&d, 2000u) || dl_ahead(&d, 600u)) fails++;
    printf("%s deadline: never back after 18 h of wraps (the old test was held again %d of %d checks); first look late: held %d of %d\n",
           fails ? "FAIL" : "PASS", old, (int)(18 * 3600 / 5), late, cases);
    return fails != 0;
}
