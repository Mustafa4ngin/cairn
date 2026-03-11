/* Record codec tests: encode/decode round-trip across all field types and
 * rejection of malformed/truncated records. */
#include "cairn_record.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_roundtrip(void) {
    cairn_rec_builder b;
    assert(cairn_rec_init(&b) == CAIRN_OK);
    assert(cairn_rec_add_null(&b) == CAIRN_OK);
    assert(cairn_rec_add_int(&b, 0) == CAIRN_OK);
    assert(cairn_rec_add_int(&b, -1) == CAIRN_OK);
    assert(cairn_rec_add_int(&b, 1234567890123LL) == CAIRN_OK);
    assert(cairn_rec_add_int(&b, -987654321LL) == CAIRN_OK);
    assert(cairn_rec_add_real(&b, 3.141592653589793) == CAIRN_OK);
    assert(cairn_rec_add_text(&b, "hello", 5) == CAIRN_OK);
    const char blob[4] = {0, 1, 2, 3};
    assert(cairn_rec_add_blob(&b, blob, 4) == CAIRN_OK);

    size_t len;
    const uint8_t *data = cairn_rec_finish(&b, &len);

    cairn_rec_iter it;
    assert(cairn_rec_iter_init(&it, data, len) == CAIRN_OK);
    assert(cairn_rec_field_count(&it) == 8);

    cairn_rec_field f;
    assert(cairn_rec_iter_next(&it, &f) == 1 && f.type == CAIRN_REC_NULL);
    assert(cairn_rec_iter_next(&it, &f) == 1 && f.type == CAIRN_REC_INT && f.i == 0);
    assert(cairn_rec_iter_next(&it, &f) == 1 && f.i == -1);
    assert(cairn_rec_iter_next(&it, &f) == 1 && f.i == 1234567890123LL);
    assert(cairn_rec_iter_next(&it, &f) == 1 && f.i == -987654321LL);
    assert(cairn_rec_iter_next(&it, &f) == 1 && f.type == CAIRN_REC_REAL &&
           f.r == 3.141592653589793);
    assert(cairn_rec_iter_next(&it, &f) == 1 && f.type == CAIRN_REC_TEXT &&
           f.size == 5 && memcmp(f.data, "hello", 5) == 0);
    assert(cairn_rec_iter_next(&it, &f) == 1 && f.type == CAIRN_REC_BLOB &&
           f.size == 4 && memcmp(f.data, blob, 4) == 0);
    assert(cairn_rec_iter_next(&it, &f) == 0); /* end */

    cairn_rec_free(&b);
}

static void test_malformed(void) {
    cairn_rec_iter it;
    cairn_rec_field f;

    uint8_t too_short[2] = {1, 0};
    assert(cairn_rec_iter_init(&it, too_short, 2) == CAIRN_CORRUPT);

    uint8_t bad_ver[4] = {99, 1, 0, 0};
    assert(cairn_rec_iter_init(&it, bad_ver, 4) == CAIRN_VERSION);

    /* claims one TEXT field but the length runs past the buffer */
    uint8_t overrun[] = {1, 1, 0, CAIRN_REC_TEXT, 200};
    assert(cairn_rec_iter_init(&it, overrun, sizeof(overrun)) == CAIRN_OK);
    assert(cairn_rec_iter_next(&it, &f) == -1);

    /* claims two fields but only encodes one */
    uint8_t missing[] = {1, 2, 0, CAIRN_REC_NULL};
    assert(cairn_rec_iter_init(&it, missing, sizeof(missing)) == CAIRN_OK);
    assert(cairn_rec_iter_next(&it, &f) == 1);
    assert(cairn_rec_iter_next(&it, &f) == -1); /* ran out of bytes */

    /* unknown field type */
    uint8_t unknown[] = {1, 1, 0, 200};
    assert(cairn_rec_iter_init(&it, unknown, sizeof(unknown)) == CAIRN_OK);
    assert(cairn_rec_iter_next(&it, &f) == -1);
}

int main(void) {
    test_roundtrip();
    test_malformed();
    printf("test_record: OK\n");
    return 0;
}
