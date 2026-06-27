/*
 * wal_fuzzer: parse the input as a write-ahead log image and replay its
 * committed prefix. Exercises WAL header/frame validation and the page-image
 * reassembly path with no on-disk side effects.
 */
#include "cairn_internal.h"

#include <stdint.h>
#include <string.h>

/* Sink that touches each replayed page so the bytes are actually read. */
static cairn_rc sink(void *ctx, uint32_t pgno, const uint8_t *page,
                     uint32_t page_size) {
    volatile uint32_t acc = 0;
    acc ^= pgno;
    for (uint32_t i = 0; i < page_size; i += 64)
        acc ^= page[i];
    (void)acc;
    return CAIRN_OK;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    cairn_wal_replay(data, size, sink, NULL);
    return 0;
}
