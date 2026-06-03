/* Compaction copy: cairn_copy must reproduce the main database and every named
 * sub-database, including overflow values, into a fresh file. */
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

int main(void) {
    char src[64], dst[80];
    strcpy(src, "/tmp/cairn-copysrc-XXXXXX");
    int fd = mkstemp(src);
    assert(fd >= 0);
    close(fd);
    unlink(src);
    snprintf(dst, sizeof(dst), "%s.copy", src);
    unlink(dst);

    cairn_options o = {0};
    o.page_size = 512;
    cairn_db *db;
    assert(cairn_open(src, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);

    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    /* main db with a couple of overflow values */
    for (int i = 0; i < 400; i++) {
        char k[16], v[32];
        sprintf(k, "m%05d", i);
        sprintf(v, "main-%d", i);
        assert(cairn_put(t, S(k), S(v), 0) == CAIRN_OK);
    }
    uint8_t big[9000];
    memset(big, 'Q', sizeof(big));
    cairn_val bk = S("BIG"), bv = {big, sizeof(big)};
    assert(cairn_put(t, bk, bv, 0) == CAIRN_OK);

    cairn_dbi *idx;
    assert(cairn_dbi_open(t, "index", CAIRN_CREATE, &idx) == CAIRN_OK);
    for (int i = 0; i < 250; i++) {
        char k[16], v[16];
        sprintf(k, "x%04d", i);
        sprintf(v, "idx%d", i);
        assert(cairn_dbi_put(idx, S(k), S(v), 0) == CAIRN_OK);
    }
    cairn_dbi_close(idx);
    cairn_txn_commit(t);
    cairn_close(db);

    /* copy */
    assert(cairn_copy(src, dst) == CAIRN_OK);

    /* verify the copy */
    assert(cairn_open(dst, 0, NULL, &db) == CAIRN_OK);
    assert(cairn_check(db) == CAIRN_OK);
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    for (int i = 0; i < 400; i++) {
        char k[16], v[32];
        sprintf(k, "m%05d", i);
        sprintf(v, "main-%d", i);
        cairn_val g;
        assert(cairn_get(t, S(k), &g) == CAIRN_OK);
        assert(g.size == strlen(v) && memcmp(g.data, v, g.size) == 0);
    }
    cairn_val g;
    assert(cairn_get(t, S("BIG"), &g) == CAIRN_OK && g.size == sizeof(big));
    assert(memcmp(g.data, big, sizeof(big)) == 0);

    cairn_dbi *idx2;
    assert(cairn_dbi_open(t, "index", 0, &idx2) == CAIRN_OK);
    for (int i = 0; i < 250; i++) {
        char k[16], v[16];
        sprintf(k, "x%04d", i);
        sprintf(v, "idx%d", i);
        assert(cairn_dbi_get(idx2, S(k), &g) == CAIRN_OK);
        assert(g.size == strlen(v) && memcmp(g.data, v, g.size) == 0);
    }
    cairn_dbi_close(idx2);
    cairn_txn_commit(t);
    cairn_close(db);

    unlink(src);
    unlink(dst);
    printf("test_copy: OK\n");
    return 0;
}
