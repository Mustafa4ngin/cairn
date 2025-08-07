/*
 * Small shared helpers: variable-length integers and CRC-32, plus the public
 * diagnostic strings. Endian helpers live inline in cairn_internal.h.
 */
#include "cairn_internal.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* LEB128 varints                                                     */
/* ------------------------------------------------------------------ */
/*
 * Unsigned LEB128. A 64-bit value needs at most 10 bytes. Decode refuses to
 * read past `end` and refuses encodings longer than 10 bytes.
 */
#define VARINT_MAX_BYTES 10

int cairn_varint_decode(const uint8_t *p, const uint8_t *end, uint64_t *out) {
    uint64_t result = 0;
    int shift = 0;
    int i = 0;

    while (p + i < end && i < VARINT_MAX_BYTES) {
        uint8_t byte = p[i];
        result |= (uint64_t)(byte & 0x7f) << shift;
        i++;
        if ((byte & 0x80) == 0) {
            *out = result;
            return i;
        }
        shift += 7;
    }
    return 0; /* truncated or overlong */
}

int cairn_varint_encode(uint8_t *p, uint8_t *end, uint64_t v) {
    int i = 0;
    do {
        if (p + i >= end || i >= VARINT_MAX_BYTES)
            return 0;
        uint8_t byte = (uint8_t)(v & 0x7f);
        v >>= 7;
        if (v != 0)
            byte |= 0x80;
        p[i++] = byte;
    } while (v != 0);
    return i;
}

int cairn_varint_len(uint64_t v) {
    int n = 1;
    while (v >= 0x80) {
        v >>= 7;
        n++;
    }
