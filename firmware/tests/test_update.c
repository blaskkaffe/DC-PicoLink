/* Online update (update_model.h): GitHub's release answer, the test builds' latest.json, the choice.
   gcc -O2 -Wall -o /tmp/t test_update.c && /tmp/t */
#include <stdlib.h>
#include "../update_model.h"
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

int main(void) {
    /* trimmed from api.github.com/repos/<repo>/releases/latest */
    static const char rel[] =
        "{\"url\":\"https://api.github.com/repos/blaskkaffe/DC-PicoLink/releases/1\",\"id\":1,\"tag_name\": \"v0.1.0\","
        "\"name\":\"DC-PicoLink v0.1.0\",\"draft\":false,\"published_at\":\"2026-12-10T09:00:00Z\",\"assets\":["
        "{\"name\":\"dc-picolink-v0.1.0-dreampi-setup.sh\",\"browser_download_url\":\"https://github.com/blaskkaffe/DC-PicoLink/releases/download/v0.1.0/dc-picolink-v0.1.0-dreampi-setup.sh\"},"
        "{\"name\":\"dc-picolink-v0.1.0-esp32.bin\",\"label\":null,\"browser_download_url\":\"https://github.com/blaskkaffe/DC-PicoLink/releases/download/v0.1.0/dc-picolink-v0.1.0-esp32.bin\"},"
        "{\"name\":\"dc-picolink-v0.1.0-rp2040.uf2\",\"browser_download_url\":\"https://github.com/blaskkaffe/DC-PicoLink/releases/download/v0.1.0/dc-picolink-v0.1.0-rp2040.uf2\"}],"
        "\"body\":\"## What's new\\r\\n* \\\"tag_name\\\": not this one \\u00e9\"}";
    upd_offer_t o;
    CHECK(upd_parse_release(rel, sizeof rel - 1, &o) == NULL);
    CHECK(!strcmp(o.ver, "v0.1.0") && !strcmp(o.date, "2026-12-10") && !strcmp(o.branch, "release"));
    CHECK(upd_ends(o.esp_url, "/v0.1.0/dc-picolink-v0.1.0-esp32.bin"));
    CHECK(upd_ends(o.cable_url, "/v0.1.0/dc-picolink-v0.1.0-rp2040.uf2"));
    /* a release made a moment ago: no files yet */
    static const char bare[] = "{\"tag_name\":\"v0.2.0\",\"assets\":[]}";
    CHECK(upd_parse_release(bare, sizeof bare - 1, &o) && strstr(upd_parse_release(bare, sizeof bare - 1, &o), "no firmware files"));
    /* no release at all (GitHub answers 404 with a message) */
    static const char none[] = "{\"message\":\"Not Found\",\"documentation_url\":\"https://docs.github.com\"}";
    CHECK(upd_parse_release(none, sizeof none - 1, &o) && !strcmp(upd_parse_release(none, sizeof none - 1, &o), "no release on GitHub yet"));

    static const char tst[] = "{\"version\":\"0e37202\",\"esp32\":\"dc-picolink-esp32/dc-picolink-0e37202-esp32.bin\","
                              "\"cable\":\"dc-picolink/dc-picolink-0e37202-rp2040.uf2\",\"branch\":\"main\",\"commit\":\"0e37202fc3\",\"date\":\"2026-12-09 16:59\"}\n";
    CHECK(upd_parse_test(tst, sizeof tst - 1, &o) == NULL);
    CHECK(!strcmp(o.ver, "0e37202") && !strcmp(o.branch, "main") && !strcmp(o.date, "2026-12-09 16:59"));
    CHECK(!strcmp(o.esp_url, "https://raw.githubusercontent.com/blaskkaffe/DC-PicoLink/ci-binaries/dc-picolink-esp32/dc-picolink-0e37202-esp32.bin"));
    CHECK(upd_parse_test("{}", 2, &o) != NULL);

    CHECK(upd_parse_test(tst, sizeof tst - 1, &o) == NULL);
    CHECK(upd_needed(&o, "1d105c4", "1d105c4") == 3);
    CHECK(upd_needed(&o, "0e37202", "1d105c4") == 2);       /* the ESP32 is done: only the cable */
    CHECK(upd_needed(&o, "0e37202", "0e37202") == 0);
    CHECK(upd_needed(&o, "1d105c4", "") == 1);              /* no cable answering: the ESP32 alone */
    /* dccheck over the W5500: the raw binary's path */
    char v[48], u[240];
    CHECK(upd_parse_dccheck(tst, sizeof tst - 1, v, sizeof v, u, sizeof u) != NULL);     /* older lists: none */
    static const char tdc[] = "{\"version\":\"1daa6dd\",\"esp32\":\"e.bin\",\"cable\":\"c.uf2\",\"dccheck\":\"dctest/dccheck-1daa6dd.bin\"}";
    CHECK(upd_parse_dccheck(tdc, sizeof tdc - 1, v, sizeof v, u, sizeof u) == NULL);
    CHECK(!strcmp(v, "1daa6dd") && !strcmp(u, "https://raw.githubusercontent.com/blaskkaffe/DC-PicoLink/ci-binaries/dctest/dccheck-1daa6dd.bin"));
    static const char bad[] = "{\"version\":\"x\",\"dccheck\":\"../x.bin\"}";
    CHECK(upd_parse_dccheck(bad, sizeof bad - 1, v, sizeof v, u, sizeof u) != NULL);
    printf("update: all ok (%d checks)\n", checks);
    return 0;
}
