/* A gzip file built into the firmware (tools/page_gz.py), unpacked into PSRAM with the inflate code in
   the chip's ROM: the web page for a client that takes no gzip, and the VPN profiles. */
#include <string.h>
#include <stdlib.h>
#include "miniz.h"
#include "app.h"

char *gz_open(const uint8_t *gz, size_t n, size_t *len) {
    if (n < 18 || gz[0] != 0x1F || gz[1] != 0x8B || gz[2] != 8 || gz[3]) return NULL;     /* a header without extras, as page_gz.py makes it */
    size_t want = gz[n - 4] | (size_t)gz[n - 3] << 8 | (size_t)gz[n - 2] << 16 | (size_t)gz[n - 1] << 24;
    if (want > 1024 * 1024) return NULL;
    tinfl_decompressor *d = ext_alloc(sizeof *d);
    char *o = ext_alloc(want + 1);
    if (d && o) {
        tinfl_init(d);
        size_t in = n - 18, out = want;
        tinfl_status s = tinfl_decompress(d, gz + 10, &in, (mz_uint8 *)o, (mz_uint8 *)o, &out, TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        if (s == TINFL_STATUS_DONE && out == want) { free(d); o[want] = 0; *len = want; return o; }
    }
    free(d); free(o);
    return NULL;
}
