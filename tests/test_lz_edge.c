/* LZ codec edge cases: many sizes and patterns round-trip, compressible data
 * actually shrinks, and random/garbage streams never crash the decompressor. */
#include "cairn_lz.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t lcg(uint32_t *s) {
    *s = *s * 1103515245u + 12345u;
    return *s >> 16;
}

static void roundtrip(const uint8_t *d, size_t n, int expect_shrink) {
    uint8_t *c, *u;
    size_t cl, ul;
    assert(cairn_lz_compress(d, n, &c, &cl) == CAIRN_OK);
    assert(cairn_lz_decompress(c, cl, &u, &ul) == CAIRN_OK);
    assert(ul == n && (n == 0 || memcmp(u, d, n) == 0));
    if (expect_shrink && n > 64)
        assert(cl < n);
    free(c);
    free(u);
}

int main(void) {
    size_t sizes[] = {0, 1, 2, 3, 16, 17, 255, 256, 257, 4096, 65535, 65536,
                      262144};
    int ns = (int)(sizeof(sizes) / sizeof(sizes[0]));
    uint32_t s = 7;

    for (int i = 0; i < ns; i++) {
        size_t n = sizes[i];
        uint8_t *buf = malloc(n ? n : 1);

        memset(buf, 0, n); /* zeros: very compressible */
        roundtrip(buf, n, 1);

        for (size_t j = 0; j < n; j++) /* repeating period: compressible */
            buf[j] = (uint8_t)(j % 7);
        roundtrip(buf, n, 1);

        for (size_t j = 0; j < n; j++) /* random: incompressible */
            buf[j] = (uint8_t)lcg(&s);
        roundtrip(buf, n, 0);

        free(buf);
    }

    /* feed random garbage to the decompressor: it must never crash */
    for (int t = 0; t < 5000; t++) {
        uint8_t junk[64];
        size_t n = lcg(&s) % sizeof(junk);
        for (size_t j = 0; j < n; j++)
            junk[j] = (uint8_t)lcg(&s);
        uint8_t *u;
        size_t ul;
        if (cairn_lz_decompress(junk, n, &u, &ul) == CAIRN_OK)
            free(u);
    }

    printf("test_lz_edge: OK\n");
    return 0;
}
