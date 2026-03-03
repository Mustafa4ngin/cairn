/*
 * Cairn record codec - a small self-describing serialization for typed rows,
 * suitable for storing structured values in a Cairn database. A record is a
 * one-byte version, a 16-bit field count, then that many TLV-encoded fields.
 * The decoder is fully bounds-checked and never trusts the field count or any
 * length without verifying it against the buffer.
 */
#ifndef CAIRN_RECORD_H
#define CAIRN_RECORD_H

#include "cairn.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum cairn_rec_type {
    CAIRN_REC_NULL = 0,
    CAIRN_REC_INT = 1,  /* zigzag varint signed integer */
    CAIRN_REC_REAL = 2, /* IEEE-754 double, little-endian */
    CAIRN_REC_TEXT = 3, /* length-prefixed UTF-8 bytes    */
    CAIRN_REC_BLOB = 4  /* length-prefixed opaque bytes   */
};

/* One decoded field. For TEXT/BLOB, `data`/`size` borrow from the record
 * buffer and stay valid as long as it does. */
typedef struct cairn_rec_field {
    uint8_t type;
    int64_t i;
    double r;
    const uint8_t *data;
    uint32_t size;
} cairn_rec_field;

/* Builder. */
typedef struct cairn_rec_builder {
    uint8_t *buf;
    size_t len;
    size_t cap;
    uint16_t count;
} cairn_rec_builder;

cairn_rc cairn_rec_init(cairn_rec_builder *b);
cairn_rc cairn_rec_add_null(cairn_rec_builder *b);
cairn_rc cairn_rec_add_int(cairn_rec_builder *b, int64_t v);
cairn_rc cairn_rec_add_real(cairn_rec_builder *b, double v);
cairn_rc cairn_rec_add_text(cairn_rec_builder *b, const void *s, size_t n);
cairn_rc cairn_rec_add_blob(cairn_rec_builder *b, const void *s, size_t n);
/* Finalize and return the encoded bytes (owned by the builder). */
const uint8_t *cairn_rec_finish(cairn_rec_builder *b, size_t *len_out);
void cairn_rec_free(cairn_rec_builder *b);

/* Streaming decoder. */
typedef struct cairn_rec_iter {
    const uint8_t *p;
    const uint8_t *end;
    uint16_t count;
    uint16_t idx;
} cairn_rec_iter;

cairn_rc cairn_rec_iter_init(cairn_rec_iter *it, const void *data, size_t len);
uint16_t cairn_rec_field_count(const cairn_rec_iter *it);
/* Returns 1 on a decoded field, 0 at the end, -1 on a malformed record. */
int cairn_rec_iter_next(cairn_rec_iter *it, cairn_rec_field *out);

#ifdef __cplusplus
}
#endif

#endif /* CAIRN_RECORD_H */
