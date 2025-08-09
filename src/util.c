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
    return n;
}

/* ------------------------------------------------------------------ */
/* CRC-32 (IEEE 802.3, reflected). cairn_crc32(0, ...) matches zlib.   */
/* ------------------------------------------------------------------ */

static uint32_t crc_table[256];
static int crc_table_ready = 0;

static void crc_init(void) {
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        crc_table[n] = c;
    }
    crc_table_ready = 1;
}

uint32_t cairn_crc32(uint32_t seed, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    if (!crc_table_ready)
        crc_init();
    uint32_t crc = ~seed;
    for (size_t i = 0; i < len; i++)
        crc = crc_table[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
    return ~crc;
}

/* ------------------------------------------------------------------ */
/* Public diagnostics                                                 */
/* ------------------------------------------------------------------ */

const char *cairn_strerror(cairn_rc rc) {
    switch (rc) {
    case CAIRN_OK:        return "ok";
    case CAIRN_NOTFOUND:  return "key not found";
    case CAIRN_CORRUPT:   return "database is corrupt";
    case CAIRN_IOERR:     return "i/o error";
    case CAIRN_NOMEM:     return "out of memory";
    case CAIRN_INVAL:     return "invalid argument";
    case CAIRN_FULL:      return "database full";
    case CAIRN_READONLY:  return "read-only transaction";
    case CAIRN_CONFLICT:  return "write conflict";
    case CAIRN_BUSY:      return "resource busy";
    case CAIRN_VERSION:   return "unsupported format version";
    case CAIRN_EXISTS:    return "key already exists";
    }
    return "unknown error";
}

const char *cairn_version_string(void) {
    return "cairn 0.9.0";
}
