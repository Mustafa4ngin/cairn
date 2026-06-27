/*
 * lz_fuzzer: decompress the input as an lz stream. The decompressor must reject
 * every malformed stream without reading or writing out of bounds.
 */
#include "cairn_lz.h"

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    uint8_t *out;
    size_t out_len;
    if (cairn_lz_decompress(data, size, &out, &out_len) == CAIRN_OK) {
        volatile uint8_t acc = 0;
        for (size_t i = 0; i < out_len; i += 97)
            acc ^= out[i];
        (void)acc;
        free(out);
    }
    return 0;
}
