/* Host test: sesssum_model.h, the summary on top of the session file. The text goes in whole and cut
   into pieces of every size up to 40; and the status lines it looks for are the ones the sources print. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "../sesssum_model.h"

static int fails;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL %s\n", m); fails++; } } while (0)
static const char T[] =
    "---- the box started again: the 40 KB above are from before, kept in its flash ----\n"
    "    0.4 [esp32] DC-PicoLink ESP32 side 0.5.0.26-x starting; reset: a CRASH (panic)\n"
    "    0.5 [esp32]   before: [esp32] Save backups: FAULT: x\n"
    "   20.0 [esp32] Save backups: FAULT: the cloud did not answer (7)\n"
    "   90.0 [esp32] Save backups: FAULT: the cloud did not answer (7)\n"
    "   95.1 [esp32] Virtual SD card: 2 files kept, 0 deleted (310 ms)\n"
    "   96.1 [esp32] Virtual SD card: 1 files kept, 0 deleted (90 ms)\n"
    "  100.0 [serDC>] Save backups: FAULT: typed by the Dreamcast\n"
    "  172.9 [esp32] Dreamcast test report (serial) received: pass=11 fail=0 skip=0\n"
    "RESULT pass=11 fail=0 skip=0\n"
    "FAIL 3 w5500 Wi-Fi: lost\n"
    "  413.1 [esp32] Dreamcast test report (speed) received: pass=23 fail=3 skip=0\n";
static bool src_has(const char *f, const char *w) {
    FILE *h = fopen(f, "rb"); if (!h) return false;
    static char b[400000]; size_t n = fread(b, 1, sizeof b - 1, h); fclose(h); b[n] = 0;
    return strstr(b, w) != NULL;
}
int main(void) {
    static sm_t s; char o[4096], a[4096];
    sm_feed(&s, T, sizeof T - 1); sm_text(&s, a, sizeof a);
    CHECK(s.restarts == 1, "one restart");
    CHECK(strstr(a, "crash or power dip: 1, first at 0.4 s"), "the crash");
    CHECK(strstr(a, "cloud copy: 2, first at 20.0 s"), "two cloud faults, not the one repeated after the crash or from the Dreamcast");
    CHECK(!strstr(a, "Wi-Fi lost"), "a line of a report is no status line");
    CHECK(strstr(a, "  serial: pass=11 fail=0 skip=0\n  speed: pass=23 fail=3 skip=0\n"), "the results in order");
    CHECK(strstr(a, "Slowest save to flash: 310 ms"), "the slowest save");
    for (uint32_t k = 1; k <= 40; k++) {
        memset(&s, 0, sizeof s);
        for (uint32_t i = 0; i < sizeof T - 1; i += k) sm_feed(&s, T + i, sizeof T - 1 - i < k ? (uint32_t)(sizeof T - 1 - i) : k);
        sm_text(&s, o, sizeof o); CHECK(!strcmp(o, a), "pieces give the same");
    }
    memset(&s, 0, sizeof s); sm_text(&s, o, sizeof o); CHECK(strstr(o, "Faults: none"), "an empty log");
    memset(&s, 0, sizeof s); for (int i = 0; i < 5000; i++) sm_feed(&s, "xxxxxxx", 7);
    sm_feed(&s, "\n", 1); for (int i = 0; i < 30; i++) sm_feed(&s, "  9.0 [esp32] Dreamcast test report (sd) received: pass=1\n", 59);
    CHECK(sm_text(&s, o, 60) == 59, "a short buffer");
    /* the words are in the sources */
    static const struct { const char *f, *w; } W[] = {
        { "../esp32/main/main.c", "starting; reset: %s" }, { "../esp32/main/main.c", "\"a CRASH" }, { "../esp32/main/main.c", "\"BROWNOUT" },
        { "../esp32/main/main.c", "---- the box started again" }, { "../esp32/main/main.c", "memory: PSRAM went down to" }, { "../esp32/main/main.c", "memory: internal RAM went down to" },
        { "../esp32/main/vcard.c", "a save is NOT kept yet" }, { "../esp32/main/vcard.c", "Virtual SD card: FAULT" }, { "../esp32/main/vcard.c", "files kept, %lu deleted (%d ms)" },
        { "../esp32/main/cloudsave.c", "Save backups: FAULT" }, { "../esp32/main/wifi.c", "Wi-Fi: lost" }, { "../esp32/main/dclog.c", "Dreamcast test report (%s) received: %s" },
        { "main.c", "SD card: removed or not answering" }, { "main.c", "esp32 link: down" } };
    for (size_t i = 0; i < sizeof W / sizeof W[0]; i++) if (!src_has(W[i].f, W[i].w)) { printf("FAIL %s has no \"%s\"\n", W[i].f, W[i].w); fails++; }
    printf(fails ? "sesssum: %d failures\n" : "sesssum: all ok\n", fails);
    return fails != 0;
}
