/* Host test: httpclose_model.h, when the box's web server closes after its answer. */
#include <stdio.h>
#include "../httpclose_model.h"

static int fails, n;
#define CHECK(c, msg) do { n++; if (!(c)) { printf("FAIL %s (line %d)\n", msg, __LINE__); fails++; } } while (0)

int main(void) {
    CHECK(http_close_after("close", false), "a phone asking for close gets it");
    CHECK(http_close_after("Close", true), "case does not matter");
    CHECK(http_close_after("keep-alive, CLOSE", false), "close among other tokens");
    CHECK(!http_close_after(NULL, false), "a browser without the header stays open (HTTP/1.1)");
    CHECK(!http_close_after("keep-alive", false), "keep-alive stays open");
    CHECK(!http_close_after("Keep-Alive", true), "a Dreamcast program asking for keep-alive gets it");
    CHECK(http_close_after(NULL, true), "a Dreamcast program without the header: closed (HTTP/1.0)");
    CHECK(http_close_after("Upgrade", true), "another token from the Dreamcast: closed");
    CHECK(!http_close_after("Upgrade", false), "another token from a browser: open");
    if (fails) return 1;
    printf("%d checks\n", n);
    return 0;
}
