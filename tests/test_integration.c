/* Integration: use the record codec and lz compressor together with the
 * database, the way an application layered on Cairn would. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"
#include "cairn_lz.h"
#include "cairn_record.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static cairn_db *open_tmp(char *path) {
    strcpy(path, "/tmp/cairn-int-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, NULL, &db) == CAIRN_OK);
    return db;
}

/* store 200 typed records, then read them back and decode */
static void test_records_in_db(cairn_db *db) {
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < 200; i++) {
        cairn_rec_builder b;
        cairn_rec_init(&b);
        cairn_rec_add_int(&b, i);
        cairn_rec_add_int(&b, (int64_t)i * i - 7);
        char name[32];
        sprintf(name, "row-%d", i);
        cairn_rec_add_text(&b, name, strlen(name));
        cairn_rec_add_real(&b, i + 0.5);
        size_t len;
        const uint8_t *enc = cairn_rec_finish(&b, &len);

        char k[16];
        sprintf(k, "r%05d", i);
        cairn_val key = {k, strlen(k)}, val = {enc, len};
        assert(cairn_put(t, key, val, 0) == CAIRN_OK);
        cairn_rec_free(&b);
    }
    cairn_txn_commit(t);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    for (int i = 0; i < 200; i++) {
        char k[16];
        sprintf(k, "r%05d", i);
        cairn_val got;
        assert(cairn_get(t, S(k), &got) == CAIRN_OK);

        cairn_rec_iter it;
        assert(cairn_rec_iter_init(&it, got.data, got.size) == CAIRN_OK);
        assert(cairn_rec_field_count(&it) == 4);
        cairn_rec_field f;
        assert(cairn_rec_iter_next(&it, &f) == 1 && f.i == i);
        assert(cairn_rec_iter_next(&it, &f) == 1 && f.i == (int64_t)i * i - 7);
        assert(cairn_rec_iter_next(&it, &f) == 1 && f.type == CAIRN_REC_TEXT);
        char name[32];
        sprintf(name, "row-%d", i);
        assert(f.size == strlen(name) && memcmp(f.data, name, f.size) == 0);
        assert(cairn_rec_iter_next(&it, &f) == 1 && f.r == i + 0.5);
    }
    cairn_txn_commit(t);
}

/* store a compressed blob and round-trip it through the db */
static void test_compressed_value(cairn_db *db) {
    size_t n = 40000;
    uint8_t *orig = malloc(n);
    for (size_t i = 0; i < n; i++)
        orig[i] = (uint8_t)((i / 17) % 13); /* compressible */

    uint8_t *comp;
    size_t clen;
    assert(cairn_lz_compress(orig, n, &comp, &clen) == CAIRN_OK);
    assert(clen < n); /* actually shrank */

    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    cairn_val key = S("blob"), val = {comp, clen};
    assert(cairn_put(t, key, val, 0) == CAIRN_OK);
    cairn_txn_commit(t);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_val got;
    assert(cairn_get(t, S("blob"), &got) == CAIRN_OK);
    uint8_t *dec;
    size_t dlen;
    assert(cairn_lz_decompress(got.data, got.size, &dec, &dlen) == CAIRN_OK);
    assert(dlen == n && memcmp(dec, orig, n) == 0);
    cairn_txn_commit(t);

    free(orig);
    free(comp);
    free(dec);
}

int main(void) {
    char path[64];
    cairn_db *db = open_tmp(path);
    test_records_in_db(db);
    test_compressed_value(db);
    cairn_close(db);
    unlink(path);
    printf("test_integration: OK\n");
    return 0;
}
