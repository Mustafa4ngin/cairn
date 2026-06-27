/*
 * archive_fuzzer: parse an archive image, touching the name/key/value bytes of
 * every frame. The replay parser must reject malformed input without reading
 * out of bounds.
 */
#include "cairn_archive.h"

#include <stdint.h>
#include <stddef.h>

static cairn_rc cb(void *ctx, const cairn_ar_event *ev) {
    volatile uint8_t acc = 0;
    for (uint32_t i = 0; i < ev->namelen; i += 8)
        acc ^= ev->name[i];
    for (uint32_t i = 0; i < ev->klen; i += 8)
        acc ^= ev->key[i];
    for (uint32_t i = 0; i < ev->vlen; i += 64)
        acc ^= ev->val[i];
    (void)acc;
    (void)ctx;
    return CAIRN_OK;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    cairn_archive_replay(data, size, cb, NULL);
    return 0;
}
