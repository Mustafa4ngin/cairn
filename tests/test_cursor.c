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
