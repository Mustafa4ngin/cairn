/* Cursor semantics: ordered forward/backward iteration, seek lower-bound
 * behaviour, boundaries and interaction with deletion. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define N 500

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static cairn_db *open_tmp(char *path) {
    strcpy(path, "/tmp/cairn-cur-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_options o = {0};
    o.page_size = 512; /* force a multi-level tree */
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);
    return db;
}

static void load(cairn_db *db) {
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < N; i++) {
        char k[16], v[16];
        sprintf(k, "k%05d", i);
        sprintf(v, "v%d", i);
        assert(cairn_put(t, S(k), S(v), 0) == CAIRN_OK);
    }
    cairn_txn_commit(t);
}

int main(void) {
    char path[64];
    cairn_db *db = open_tmp(path);

    /* empty database */
    cairn_txn *t;
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_cursor *c;
    cairn_cursor_open(t, &c);
    cairn_val k, v;
    assert(cairn_cursor_first(c, &k, &v) == CAIRN_NOTFOUND);
    assert(cairn_cursor_last(c, &k, &v) == CAIRN_NOTFOUND);
    cairn_cursor_close(c);
    cairn_txn_commit(t);

    load(db);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_cursor_open(t, &c);

    /* forward scan is strictly ascending and complete */
    int count = 0, expect = 0;
    for (cairn_rc rc = cairn_cursor_first(c, &k, &v); rc == CAIRN_OK;
         rc = cairn_cursor_next(c, &k, &v)) {
        char want[16];
        sprintf(want, "k%05d", expect++);
        assert(k.size == strlen(want) && memcmp(k.data, want, k.size) == 0);
        count++;
    }
    assert(count == N);

    /* backward scan is strictly descending and complete */
    count = 0;
    expect = N - 1;
    for (cairn_rc rc = cairn_cursor_last(c, &k, &v); rc == CAIRN_OK;
         rc = cairn_cursor_prev(c, &k, &v)) {
        char want[16];
        sprintf(want, "k%05d", expect--);
        assert(k.size == strlen(want) && memcmp(k.data, want, k.size) == 0);
        count++;
    }
    assert(count == N);

    /* seek to an exact key */
    assert(cairn_cursor_seek(c, S("k00100"), &k, &v) == CAIRN_OK);
    assert(memcmp(k.data, "k00100", 6) == 0);
    /* next then prev returns to the same place */
    assert(cairn_cursor_next(c, &k, &v) == CAIRN_OK);
    assert(memcmp(k.data, "k00101", 6) == 0);
    assert(cairn_cursor_prev(c, &k, &v) == CAIRN_OK);
    assert(memcmp(k.data, "k00100", 6) == 0);

    /* seek to a missing key lands on the next greater key */
    assert(cairn_cursor_seek(c, S("k00100x"), &k, &v) == CAIRN_OK);
    assert(memcmp(k.data, "k00101", 6) == 0);

    /* seek before the first key lands on the first key */
    assert(cairn_cursor_seek(c, S("a"), &k, &v) == CAIRN_OK);
    assert(memcmp(k.data, "k00000", 6) == 0);

    /* seek past the last key finds nothing */
    assert(cairn_cursor_seek(c, S("z"), &k, &v) == CAIRN_NOTFOUND);

    cairn_cursor_close(c);
    cairn_txn_commit(t);

    /* delete the odd keys, confirm the scan skips them */
    cairn_txn_begin(db, 0, &t);
    for (int i = 1; i < N; i += 2) {
        char kk[16];
        sprintf(kk, "k%05d", i);
        assert(cairn_del(t, S(kk)) == CAIRN_OK);
    }
    cairn_txn_commit(t);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_cursor_open(t, &c);
    count = 0;
    expect = 0;
    for (cairn_rc rc = cairn_cursor_first(c, &k, &v); rc == CAIRN_OK;
         rc = cairn_cursor_next(c, &k, &v)) {
        char want[16];
        sprintf(want, "k%05d", expect);
        assert(memcmp(k.data, want, k.size) == 0);
        expect += 2;
        count++;
    }
    assert(count == N / 2);
    cairn_cursor_close(c);
    cairn_txn_commit(t);

    cairn_close(db);
    unlink(path);
    printf("test_cursor: OK\n");
    return 0;
}
