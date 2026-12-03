/* dpbba_model.h: the DreamPi BBA Link question from DC99-patched games */
#include <stdio.h>
#include <assert.h>
#include "dpbba_model.h"

int main(void) {
    const uint32_t dc = 0xC0A86202u;                                   /* 192.168.98.2 */
    assert(dpbba_answer((const uint8_t *)"DPBBA?", 6, true, dc));
    assert(dpbba_answer((const uint8_t *)"DPBBA?\0\0", 8, true, dc));   /* the DreamPi reads 64 bytes, checks six */
    assert(!dpbba_answer((const uint8_t *)"DPBBA?", 6, false, dc));     /* the uplink: never */
    assert(!dpbba_answer((const uint8_t *)"DPBBA", 5, true, dc));
    assert(!dpbba_answer((const uint8_t *)"DPBBA!", 6, true, dc));      /* our own answer echoed back */
    assert(!dpbba_answer((const uint8_t *)"dpbba?", 6, true, dc));
    assert(!dpbba_answer((const uint8_t *)"DPBBA?", 6, true, 0));
    assert(!dpbba_answer((const uint8_t *)"DPBBA?", 6, true, 0xffffffffu));
    assert(!dpbba_answer((const uint8_t *)"DPBBA?", 6, true, 0xE0000001u));
    assert(!dpbba_answer(NULL, 6, true, dc));
    assert(DPBBA_PORT == 9998 && DPBBA_ANSWER_LEN == sizeof DPBBA_ANSWER - 1);
    printf("10 checks ok\n");
    return 0;
}
