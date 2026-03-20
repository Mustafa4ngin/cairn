/*
 * LZSS compressor/decompressor. See include/cairn_lz.h for the stream layout.
 * The matcher is a single-candidate hash table over 3-byte prefixes: cheap,
 * deterministic, and good enough to compress the repetitive values typical of
 * structured records.
 */
#include "cairn_lz.h"

#include "cairn_internal.h"

#include <stdlib.h>
#include <string.h>

#define LZ_MIN_MATCH 3
#define LZ_MAX_MATCH (15 + LZ_MIN_MATCH) /* 4-bit length code */
#define LZ_MAX_DIST 4095                 /* 12-bit distance */
#define LZ_HASH_BITS 13
#define LZ_HASH_SIZE (1u << LZ_HASH_BITS)

static uint32_t hash3(const uint8_t *p) {
    uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
    return (v * 2654435761u) >> (32 - LZ_HASH_BITS);
}

/* ------------------------------------------------------------------ */
/* compress                                                           */
/* ------------------------------------------------------------------ */

cairn_rc cairn_lz_compress(const void *src, size_t n, uint8_t **out,
                           size_t *out_len) {
    if (n > 0xFFFFFFFFu)
        return CAIRN_INVAL;
    const uint8_t *in = src;

    /* Worst case: every byte a literal => 1 tag bit each => n + n/8 + header. */
    size_t cap = 4 + n + (n / 8) + 16;
    uint8_t *o = malloc(cap);
    if (!o)
        return CAIRN_NOMEM;
    cairn_put_u32(o, (uint32_t)n);
    size_t op = 4;

    int32_t *head = malloc(LZ_HASH_SIZE * sizeof(int32_t));
    if (!head) {
        free(o);
        return CAIRN_NOMEM;
    }
    for (uint32_t i = 0; i < LZ_HASH_SIZE; i++)
        head[i] = -1;

    size_t pos = 0;
    while (pos < n) {
        size_t tag_pos = op++;
        uint8_t tag = 0;
        int bit = 0;

        while (bit < 8 && pos < n) {
            size_t best_len = 0, best_off = 0;
            if (pos + LZ_MIN_MATCH <= n) {
                uint32_t h = hash3(in + pos);
                int32_t cand = head[h];
                head[h] = (int32_t)pos;
                if (cand >= 0 && (size_t)cand < pos) {
                    size_t off = pos - (size_t)cand;
                    if (off <= LZ_MAX_DIST) {
                        size_t max = n - pos;
                        if (max > LZ_MAX_MATCH)
                            max = LZ_MAX_MATCH;
                        size_t l = 0;
                        while (l < max && in[cand + l] == in[pos + l])
                            l++;
                        if (l >= LZ_MIN_MATCH) {
                            best_len = l;
                            best_off = off;
                        }
                    }
                }
            }

            if (best_len >= LZ_MIN_MATCH) {
                uint8_t lenc = (uint8_t)(best_len - LZ_MIN_MATCH);
                o[op++] = (uint8_t)(best_off & 0xFF);
                o[op++] = (uint8_t)((((best_off >> 8) & 0x0F) << 4) | lenc);
                pos += best_len;
                /* tag bit 0 => match */
            } else {
                tag |= (uint8_t)(1u << bit); /* literal */
                o[op++] = in[pos++];
            }
            bit++;
        }
        o[tag_pos] = tag;
    }

    free(head);
    *out = o;
    *out_len = op;
    return CAIRN_OK;
}

/* ------------------------------------------------------------------ */
