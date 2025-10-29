/* Overflow-value tests: a range of large value sizes, many concurrent chains,
 * overwrite/delete, and persistence across reopen. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static void fill(uint8_t *b, size_t n, int salt) {
    for (size_t i = 0; i < n; i++)
        b[i] = (uint8_t)(i * 31 + salt);
}

static cairn_db *open_tmp(char *path) {
    strcpy(path, "/tmp/cairn-ovf-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_options o = {0};
    o.page_size = 1024;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);
    return db;
}

int main(void) {
    char path[64];
    cairn_db *db = open_tmp(path);

    size_t sizes[] = {800, 1024, 1025, 4000, 20000, 100000, 500000};
    int nsizes = (int)(sizeof(sizes) / sizeof(sizes[0]));

    /* one entry per size, spanning chains of very different lengths */
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < nsizes; i++) {
        uint8_t *b = malloc(sizes[i]);
        fill(b, sizes[i], i);
        char k[16];
        sprintf(k, "size%d", i);
        cairn_val key = {k, strlen(k)}, val = {b, sizes[i]};
        assert(cairn_put(t, key, val, 0) == CAIRN_OK);
        free(b);
    }
    cairn_txn_commit(t);

    /* read them back */
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    for (int i = 0; i < nsizes; i++) {
        char k[16];
        sprintf(k, "size%d", i);
        cairn_val got;
        assert(cairn_get(t, S(k), &got) == CAIRN_OK);
        assert(got.size == sizes[i]);
        uint8_t *b = malloc(sizes[i]);
        fill(b, sizes[i], i);
        assert(memcmp(got.data, b, sizes[i]) == 0);
        free(b);
    }
    cairn_txn_commit(t);

    /* many medium chains, then overwrite half with a different size */
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < 200; i++) {
        uint8_t b[6000];
        fill(b, sizeof(b), i);
        char k[16];
        sprintf(k, "m%04d", i);
        cairn_val key = {k, strlen(k)}, val = {b, sizeof(b)};
        assert(cairn_put(t, key, val, 0) == CAIRN_OK);
    }
    for (int i = 0; i < 200; i += 2) {
        uint8_t b[3000];
        fill(b, sizeof(b), i + 1000);
        char k[16];
        sprintf(k, "m%04d", i);
        cairn_val key = {k, strlen(k)}, val = {b, sizeof(b)};
        assert(cairn_put(t, key, val, 0) == CAIRN_OK);
    }
    cairn_txn_commit(t);

    /* delete the odd ones, reopen, verify the rest */
    cairn_txn_begin(db, 0, &t);
    for (int i = 1; i < 200; i += 2) {
        char k[16];
        sprintf(k, "m%04d", i);
        assert(cairn_del(t, S(k)) == CAIRN_OK);
    }
    cairn_txn_commit(t);
    cairn_close(db);

    assert(cairn_open(path, 0, NULL, &db) == CAIRN_OK);
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    for (int i = 0; i < 200; i++) {
        char k[16];
        sprintf(k, "m%04d", i);
        cairn_val got;
        cairn_rc rc = cairn_get(t, S(k), &got);
        if (i % 2 == 1) {
            assert(rc == CAIRN_NOTFOUND);
        } else {
            assert(rc == CAIRN_OK);
            assert(got.size == 3000);
            uint8_t b[3000];
            fill(b, sizeof(b), i + 1000);
            assert(memcmp(got.data, b, 3000) == 0);
        }
    }
    cairn_txn_commit(t);
    cairn_close(db);
    unlink(path);

    printf("test_overflow: OK\n");
    return 0;
}
