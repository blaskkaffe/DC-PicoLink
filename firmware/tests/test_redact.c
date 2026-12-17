/* redact_model.h: the Wi-Fi name, the public address and the box's IDs leave a shared log; MAC
   addresses keep their first half; nothing else changes. */
#include <stdio.h>
#include "../redact_model.h"
int main(void) {
    int fails = 0;
    rd_t r = { 0 };
    rd_add(&r, "wedonthavewifi", "<wifi>");
    rd_add(&r, "81.2.3.4", "<public ip>");
    rd_add(&r, "77b8e8179249", "<dcnow id>");
    rd_add(&r, "DFF9", "xxxx");
    rd_add(&r, "ab", "never");                                   /* too short to look for: ignored */
    char b[512] = "{\"ap\":\"DC-PicoLink-DFF9\",\"ssid\":\"wedonthavewifi\"} public 81.2.3.4, router 192.168.1.1; "
                  "MAC 02:64:1b:0d:f6:a0 id {\"own\":\"77b8e8179249\"} game 216.239.34.21 ab";
    size_t n = rd_apply(&r, b, strlen(b), sizeof b);
    const char *want = "{\"ap\":\"DC-PicoLink-xxxx\",\"ssid\":\"<wifi>\"} public <public ip>, router 192.168.1.1; "
                       "MAC 02:64:1b:xx:xx:xx id {\"own\":\"<dcnow id>\"} game 216.239.34.21 ab";
    if (strcmp(b, want) || n != strlen(want)) { fails++; printf("got  %s\nwant %s\n", b, want); }
    char small[24] = "x wedonthavewifi y";                           /* growing past the end: cut, never overrun */
    rd_t r2 = { 0 }; rd_add(&r2, "wedonthavewifi", "<a much longer replacement>");
    n = rd_apply(&r2, small, strlen(small), sizeof small);
    if (n >= sizeof small || small[n]) fails++;
    if (rd_keep(&r) < 17) fails++;
    printf("%s redact: Wi-Fi name, public address, IDs and MAC halves out; the rest unchanged\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
