/*
 * cairn_lz - a small LZSS-style byte compressor used to shrink large values
 * before they are spilled to overflow pages. The stream is a 32-bit
 * little-endian uncompressed length followed by groups of one tag byte and up
 * to eight tokens; each tag bit selects a literal byte (1) or a back-reference
 * (0) encoded as two bytes: a 12-bit distance and a 4-bit length code.
 *
 * The decompressor validates every back-reference distance and length against
 * the output produced so far and the declared output size.
 */
#ifndef CAIRN_LZ_H
#define CAIRN_LZ_H

#include "cairn.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Largest output a single decompress call will allocate. */
#define CAIRN_LZ_MAX_OUTPUT (64u << 20)

/* Compress `src`/`n` into a freshly allocated buffer (*out / *out_len). */
cairn_rc cairn_lz_compress(const void *src, size_t n, uint8_t **out,
                           size_t *out_len);

/* Decompress an lz stream into a freshly allocated buffer. Returns
 * CAIRN_CORRUPT on any malformed token, oversized output, or length mismatch. */
cairn_rc cairn_lz_decompress(const void *src, size_t n, uint8_t **out,
                             size_t *out_len);

/* Decompress an lz stream into a caller-provided buffer of `dstcap` bytes.
 * Used to expand compressed values directly into the reassembly buffer. */
cairn_rc cairn_lz_decompress_into(uint8_t *dst, size_t dstcap, const void *src,
                                  size_t n);

#ifdef __cplusplus
}
#endif

#endif /* CAIRN_LZ_H */
