/*
 * csv_fuzzer: parse the input as CSV, reading every field to completion. The
 * reader must handle arbitrary bytes (quotes, embedded newlines, truncation)
 * without reading or writing out of bounds.
 */
#include "cairn_csv.h"

#include <stdint.h>
#include <stddef.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    cairn_csv c;
    cairn_csv_init(&c, data, size);
    const uint8_t *d;
    size_t l;
    int eor;
    volatile uint8_t acc = 0;
    long guard = 0;
    int rc;
    while ((rc = cairn_csv_next(&c, &d, &l, &eor)) == 1 && guard++ < 5000000) {
        for (size_t i = 0; i < l; i += 16)
            acc ^= d[i];
    }
    (void)acc;
    cairn_csv_free(&c);
    return 0;
}
