/* Record codec edge cases: empty records, many fields, extreme integers, and
 * large text/blob payloads. */
#include "cairn_record.h"

#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_empty(void) {
    cairn_rec_builder b;
    cairn_rec_init(&b);
    size_t len;
    const uint8_t *d = cairn_rec_finish(&b, &len);
    cairn_rec_iter it;
    assert(cairn_rec_iter_init(&it, d, len) == CAIRN_OK);
    assert(cairn_rec_field_count(&it) == 0);
    cairn_rec_field f;
    assert(cairn_rec_iter_next(&it, &f) == 0);
    cairn_rec_free(&b);
}

static void test_many_fields(void) {
    cairn_rec_builder b;
    cairn_rec_init(&b);
    for (int i = 0; i < 1000; i++)
        assert(cairn_rec_add_int(&b, i * 3 - 1) == CAIRN_OK);
    size_t len;
    const uint8_t *d = cairn_rec_finish(&b, &len);
    cairn_rec_iter it;
    assert(cairn_rec_iter_init(&it, d, len) == CAIRN_OK);
    assert(cairn_rec_field_count(&it) == 1000);
    cairn_rec_field f;
    for (int i = 0; i < 1000; i++) {
        assert(cairn_rec_iter_next(&it, &f) == 1);
        assert(f.i == i * 3 - 1);
    }
    assert(cairn_rec_iter_next(&it, &f) == 0);
    cairn_rec_free(&b);
}

static void test_extremes(void) {
    cairn_rec_builder b;
    cairn_rec_init(&b);
    int64_t vals[] = {0, -1, 1, INT64_MAX, INT64_MIN, INT32_MAX, INT32_MIN};
    int n = (int)(sizeof(vals) / sizeof(vals[0]));
    for (int i = 0; i < n; i++)
        cairn_rec_add_int(&b, vals[i]);
    size_t len;
    const uint8_t *d = cairn_rec_finish(&b, &len);
    cairn_rec_iter it;
    cairn_rec_iter_init(&it, d, len);
    cairn_rec_field f;
    for (int i = 0; i < n; i++) {
        assert(cairn_rec_iter_next(&it, &f) == 1);
        assert(f.i == vals[i]);
    }
    cairn_rec_free(&b);
}

static void test_large_payloads(void) {
    size_t big = 100000;
    char *text = malloc(big);
    memset(text, 'T', big);
    uint8_t *blob = malloc(big);
    for (size_t i = 0; i < big; i++)
        blob[i] = (uint8_t)(i * 7);

    cairn_rec_builder b;
    cairn_rec_init(&b);
    cairn_rec_add_text(&b, text, big);
    cairn_rec_add_blob(&b, blob, big);
    cairn_rec_add_null(&b);
    size_t len;
    const uint8_t *d = cairn_rec_finish(&b, &len);

    cairn_rec_iter it;
    cairn_rec_iter_init(&it, d, len);
    cairn_rec_field f;
    assert(cairn_rec_iter_next(&it, &f) == 1 && f.type == CAIRN_REC_TEXT &&
           f.size == big && memcmp(f.data, text, big) == 0);
    assert(cairn_rec_iter_next(&it, &f) == 1 && f.type == CAIRN_REC_BLOB &&
           f.size == big && memcmp(f.data, blob, big) == 0);
    assert(cairn_rec_iter_next(&it, &f) == 1 && f.type == CAIRN_REC_NULL);
    cairn_rec_free(&b);
    free(text);
    free(blob);
}

int main(void) {
    test_empty();
    test_many_fields();
    test_extremes();
    test_large_payloads();
    printf("test_record_edge: OK\n");
    return 0;
}
