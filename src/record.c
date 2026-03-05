/*
 * Record codec implementation. Encoding grows a heap buffer; decoding walks the
 * buffer with strict bounds checks. Integers use zigzag varints so small
 * magnitudes of either sign stay compact; reals are stored as raw little-endian
 * IEEE-754 doubles; text and blobs are length-prefixed.
 */
#include "cairn_record.h"

#include "cairn_internal.h"

#include <stdlib.h>
#include <string.h>

#define REC_VERSION 1
#define REC_HDR 3 /* version(1) + count(2) */

/* ------------------------------------------------------------------ */
/* builder                                                            */
/* ------------------------------------------------------------------ */

static cairn_rc ensure(cairn_rec_builder *b, size_t extra) {
    if (b->len + extra <= b->cap)
        return CAIRN_OK;
    size_t cap = b->cap ? b->cap : 64;
    while (cap < b->len + extra)
        cap *= 2;
    uint8_t *nb = realloc(b->buf, cap);
    if (!nb)
        return CAIRN_NOMEM;
    b->buf = nb;
    b->cap = cap;
    return CAIRN_OK;
}

static cairn_rc put_byte(cairn_rec_builder *b, uint8_t v) {
    cairn_rc rc = ensure(b, 1);
    if (rc != CAIRN_OK)
        return rc;
    b->buf[b->len++] = v;
    return CAIRN_OK;
}

static cairn_rc put_varint(cairn_rec_builder *b, uint64_t v) {
    uint8_t tmp[10];
    int n = cairn_varint_encode(tmp, tmp + sizeof(tmp), v);
    cairn_rc rc = ensure(b, (size_t)n);
    if (rc != CAIRN_OK)
        return rc;
    memcpy(b->buf + b->len, tmp, (size_t)n);
    b->len += (size_t)n;
    return CAIRN_OK;
}

static cairn_rc put_bytes(cairn_rec_builder *b, const void *s, size_t n) {
    cairn_rc rc = ensure(b, n);
    if (rc != CAIRN_OK)
        return rc;
    if (n)
        memcpy(b->buf + b->len, s, n);
    b->len += n;
    return CAIRN_OK;
}

static uint64_t zigzag_encode(int64_t v) {
    return ((uint64_t)v << 1) ^ (uint64_t)(v >> 63);
}
static int64_t zigzag_decode(uint64_t v) {
    return (int64_t)(v >> 1) ^ -(int64_t)(v & 1);
}

cairn_rc cairn_rec_init(cairn_rec_builder *b) {
    memset(b, 0, sizeof(*b));
    cairn_rc rc = ensure(b, REC_HDR);
    if (rc != CAIRN_OK)
        return rc;
    b->buf[0] = REC_VERSION;
    b->buf[1] = 0;
    b->buf[2] = 0;
    b->len = REC_HDR;
    b->count = 0;
    return CAIRN_OK;
}

cairn_rc cairn_rec_add_null(cairn_rec_builder *b) {
    cairn_rc rc = put_byte(b, CAIRN_REC_NULL);
    if (rc == CAIRN_OK)
        b->count++;
    return rc;
}

cairn_rc cairn_rec_add_int(cairn_rec_builder *b, int64_t v) {
    cairn_rc rc = put_byte(b, CAIRN_REC_INT);
    if (rc == CAIRN_OK)
        rc = put_varint(b, zigzag_encode(v));
    if (rc == CAIRN_OK)
        b->count++;
    return rc;
}

cairn_rc cairn_rec_add_real(cairn_rec_builder *b, double v) {
    uint64_t bits;
    memcpy(&bits, &v, 8);
    uint8_t enc[8];
    cairn_put_u64(enc, bits);
    cairn_rc rc = put_byte(b, CAIRN_REC_REAL);
    if (rc == CAIRN_OK)
        rc = put_bytes(b, enc, 8);
    if (rc == CAIRN_OK)
        b->count++;
