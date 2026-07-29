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
/* decompress                                                         */
/* ------------------------------------------------------------------ */

cairn_rc cairn_lz_decompress(const void *src, size_t n, uint8_t **out,
                             size_t *out_len) {
    const uint8_t *in = src;
    if (n < 4)
        return CAIRN_CORRUPT;
    uint32_t osize = cairn_get_u32(in);
    if (osize > CAIRN_LZ_MAX_OUTPUT)
        return CAIRN_CORRUPT;

    uint8_t *o = malloc(osize ? osize : 1);
    if (!o)
        return CAIRN_NOMEM;

    const uint8_t *ip = in + 4;
    const uint8_t *ip_end = in + n;
    size_t op = 0;

    while (ip < ip_end && op < osize) {
        uint8_t tag = *ip++;
        for (int bit = 0; bit < 8 && op < osize; bit++) {
            if (tag & (1u << bit)) {
                if (ip >= ip_end)
                    goto corrupt;
                o[op++] = *ip++;
            } else {
                if (ip + 2 > ip_end)
                    goto corrupt;
                uint8_t b0 = *ip++;
                uint8_t b1 = *ip++;
                size_t off = (((size_t)(b1 >> 4) & 0x0F) << 8) | b0;
                size_t len = (size_t)(b1 & 0x0F) + LZ_MIN_MATCH;
                if (off == 0 || off > op)
                    goto corrupt;
                if (op + len > osize)
                    goto corrupt;
                for (size_t i = 0; i < len; i++) {
                    o[op] = o[op - off];
                    op++;
                }
            }
        }
    }

    if (op != osize)
        goto corrupt;
    *out = o;
    *out_len = osize;
    return CAIRN_OK;

corrupt:
    free(o);
    return CAIRN_CORRUPT;
}

cairn_rc cairn_lz_decompress_into(uint8_t *dst, size_t dstcap, const void *src,
                                  size_t n) {
    const uint8_t *in = src;
    if (n < 4)
        return CAIRN_CORRUPT;
    uint32_t osize = cairn_get_u32(in);
    if (osize > CAIRN_LZ_MAX_OUTPUT)
        return CAIRN_CORRUPT;
    if ((size_t)osize > dstcap)
        return CAIRN_CORRUPT;

    const uint8_t *ip = in + 4;
    const uint8_t *ip_end = in + n;
    size_t op = 0;

    while (ip < ip_end && op < osize) {
        uint8_t tag = *ip++;
        for (int bit = 0; bit < 8 && op < osize; bit++) {
            if (tag & (1u << bit)) {
                if (ip >= ip_end)
                    return CAIRN_CORRUPT;
                dst[op++] = *ip++;
            } else {
                if (ip + 2 > ip_end)
                    return CAIRN_CORRUPT;
                uint8_t b0 = *ip++;
                uint8_t b1 = *ip++;
                size_t off = (((size_t)(b1 >> 4) & 0x0F) << 8) | b0;
                size_t len = (size_t)(b1 & 0x0F) + LZ_MIN_MATCH;
                if (off == 0 || off > op)
                    return CAIRN_CORRUPT;
                if (op + len > osize)
                    return CAIRN_CORRUPT;
                for (size_t i = 0; i < len; i++) {
                    dst[op] = dst[op - off];
                    op++;
                }
            }
        }
    }
    if (op != osize)
        return CAIRN_CORRUPT;
    return CAIRN_OK;
}
