/* board_model.h: telling a Pico (GP29 = VSYS/3 divider) from an RP2040-Zero (GP29 = sense wire). */
#include <stdio.h>
#include "../board_model.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* a source of v_mv behind r_k (kΩ), with the pad's pull of p_k to 0 V (down) or 3.3 V (up) */
static unsigned pull(double v_mv, double r_k, double p_k, int up) {
    double target = up ? 3300.0 : 0.0;
    if (r_k <= 0) return (unsigned)v_mv;
    if (r_k > 1e6) return (unsigned)target;                     /* nothing connected */
    return (unsigned)(v_mv + (target - v_mv) * r_k / (r_k + p_k));
}

int main(void) {
    for (double p = 40; p <= 90; p += 5) {                       /* RP2040 pulls: ~50-80 kΩ */
        for (double vsys = 4300; vsys <= 5300; vsys += 100) {    /* USB through the Schottky, or the 5V pin */
            double v = vsys / 3, r = 200.0 * 100.0 / 300.0;
            unsigned lo = pull(v, r, p, 0), hi = pull(v, r, p, 1);
            CHECK(board_gp29_is_vsys_divider(lo, hi), "Pico p=%.0f vsys=%.0f: %u/%u", p, vsys, lo, hi);
        }
        CHECK(!board_gp29_is_vsys_divider(pull(0, 1e9, p, 0), pull(0, 1e9, p, 1)), "Zero, open pin p=%.0f", p);
        for (double r = 9; r <= 12; r += 1) {                     /* sense wire: ~10 kΩ to the console's 3.3 V */
            CHECK(!board_gp29_is_vsys_divider(pull(0, r, p, 0), pull(0, r, p, 1)), "Zero, Dreamcast off p=%.0f r=%.0f", p, r);
            CHECK(!board_gp29_is_vsys_divider(pull(3300, r, p, 0), pull(3300, r, p, 1)), "Zero, Dreamcast on p=%.0f r=%.0f", p, r);
            for (double rail = 0; rail <= 3300; rail += 100)      /* the console's rail rising or falling at that moment */
                CHECK(!board_gp29_is_vsys_divider(pull(rail, r, p, 0), pull(rail, r, p, 1)), "Zero, rail %.0f p=%.0f r=%.0f", rail, p, r);
        }
    }
    printf("%s: %d checks, %d failed\n", fails ? "FAIL test_board" : "PASS test_board", checks, fails);
    return fails != 0;
}
