/*
 * record_fuzzer: decode the input as a Cairn record and walk every field,
 * touching text/blob payloads. Exercises the TLV decoder's bounds handling
 * over untrusted bytes.
 */
#include "cairn_record.h"

#include <stdint.h>
#include <stddef.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    cairn_rec_iter it;
    if (cairn_rec_iter_init(&it, data, size) != CAIRN_OK)
        return 0;

    cairn_rec_field f;
    int rc;
    volatile uint64_t acc = 0;
    while ((rc = cairn_rec_iter_next(&it, &f)) == 1) {
        switch (f.type) {
        case CAIRN_REC_INT:
            acc ^= (uint64_t)f.i;
            break;
        case CAIRN_REC_REAL:
            acc ^= (uint64_t)f.r;
            break;
        case CAIRN_REC_TEXT:
        case CAIRN_REC_BLOB:
            for (uint32_t i = 0; i < f.size; i++)
                acc ^= f.data[i];
            break;
        default:
            break;
        }
    }
    (void)acc;
    return 0;
}
