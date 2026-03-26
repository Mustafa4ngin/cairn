/* LZ codec tests: round-trip across a range of inputs plus rejection of
 * malformed streams. */
#include "cairn_lz.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void roundtrip(const uint8_t *data, size_t n) {
    uint8_t *comp, *dec;
    size_t clen, dlen;
    assert(cairn_lz_compress(data, n, &comp, &clen) == CAIRN_OK);
    assert(cairn_lz_decompress(comp, clen, &dec, &dlen) == CAIRN_OK);
    assert(dlen == n);
    assert(n == 0 || memcmp(dec, data, n) == 0);
    free(comp);
    free(dec);
}

static uint32_t lcg(uint32_t *s) {
    *s = *s * 1103515245u + 12345u;
    return *s;
}

int main(void) {
    roundtrip((const uint8_t *)"", 0);
    roundtrip((const uint8_t *)"a", 1);
    roundtrip((const uint8_t *)"abcabcabcabcabcabcabc", 21);

    const char *text =
        "the quick brown fox jumps over the lazy dog. "
        "the quick brown fox jumps over the lazy dog. "
        "the quick brown fox jumps over the lazy dog.";
    roundtrip((const uint8_t *)text, strlen(text));

    /* highly compressible */
    uint8_t zeros[8192];
    memset(zeros, 0, sizeof(zeros));
    roundtrip(zeros, sizeof(zeros));

    /* incompressible random data */
    uint8_t rnd[8192];
    uint32_t s = 1;
    for (size_t i = 0; i < sizeof(rnd); i++)
        rnd[i] = (uint8_t)(lcg(&s) >> 17);
    roundtrip(rnd, sizeof(rnd));

    /* semi-structured: runs of repeats interleaved with noise */
    uint8_t mix[16384];
    for (size_t i = 0; i < sizeof(mix); i++)
        mix[i] = (i % 64 < 40) ? (uint8_t)(i / 64) : (uint8_t)(lcg(&s) >> 19);
    roundtrip(mix, sizeof(mix));

    /* malformed streams must be rejected, not crash */
    uint8_t *dec;
    size_t dlen;
    uint8_t tiny[2] = {0, 0};
    assert(cairn_lz_decompress(tiny, 2, &dec, &dlen) == CAIRN_CORRUPT);

    uint8_t huge_hdr[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0};
    assert(cairn_lz_decompress(huge_hdr, 8, &dec, &dlen) == CAIRN_CORRUPT);

    /* claims 16 output bytes but provides a back-reference at the very start */
    uint8_t bad_ref[6] = {16, 0, 0, 0, 0x00 /*tag: all matches*/, 0x01};
    assert(cairn_lz_decompress(bad_ref, 6, &dec, &dlen) == CAIRN_CORRUPT);

    printf("test_lz: OK\n");
    return 0;
}
