/* Cursor seek/range behaviour across a multi-level tree and edge positions. */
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

static cairn_db *open_tmp(char *path) {
    strcpy(path, "/tmp/cairn-seek-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_options o = {0};
    o.page_size = 512;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);
    return db;
}

static int keyeq(cairn_val k, const char *s) {
    return k.size == strlen(s) && memcmp(k.data, s, k.size) == 0;
}

int main(void) {
    char path[64];
    cairn_db *db = open_tmp(path);

    /* even keys only: 0,2,4,... so odd keys are absent */
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < 1000; i += 2) {
        char k[16];
        sprintf(k, "k%05d", i);
        assert(cairn_put(t, S(k), S("v"), 0) == CAIRN_OK);
    }
    cairn_txn_commit(t);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_cursor *c;
    cairn_cursor_open(t, &c);
    cairn_val k, v;

    /* exact hit */
    assert(cairn_cursor_seek(c, S("k00100"), &k, &v) == CAIRN_OK);
    assert(keyeq(k, "k00100"));

    /* missing key lands on the next greater present key */
    assert(cairn_cursor_seek(c, S("k00101"), &k, &v) == CAIRN_OK);
    assert(keyeq(k, "k00102"));

    /* before the first key -> first */
    assert(cairn_cursor_seek(c, S("a"), &k, &v) == CAIRN_OK);
    assert(keyeq(k, "k00000"));

    /* past the last key -> nothing */
    assert(cairn_cursor_seek(c, S("zzz"), &k, &v) == CAIRN_NOTFOUND);

    /* seek to last, then next is empty */
    assert(cairn_cursor_seek(c, S("k00998"), &k, &v) == CAIRN_OK);
    assert(keyeq(k, "k00998"));
    assert(cairn_cursor_next(c, &k, &v) == CAIRN_NOTFOUND);

    /* seek then walk backwards across leaf boundaries */
    assert(cairn_cursor_seek(c, S("k00500"), &k, &v) == CAIRN_OK);
    assert(cairn_cursor_prev(c, &k, &v) == CAIRN_OK);
    assert(keyeq(k, "k00498"));
    assert(cairn_cursor_prev(c, &k, &v) == CAIRN_OK);
    assert(keyeq(k, "k00496"));

    cairn_cursor_close(c);
    cairn_txn_commit(t);
    cairn_close(db);
    unlink(path);

    /* single element and empty database */
    db = open_tmp(path);
    cairn_txn_begin(db, 0, &t);
    cairn_put(t, S("only"), S("1"), 0);
    cairn_txn_commit(t);
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_cursor_open(t, &c);
    assert(cairn_cursor_seek(c, S("a"), &k, &v) == CAIRN_OK && keyeq(k, "only"));
    assert(cairn_cursor_seek(c, S("zz"), &k, &v) == CAIRN_NOTFOUND);
    cairn_cursor_close(c);
    cairn_txn_commit(t);
    cairn_close(db);
    unlink(path);

    printf("test_seek: OK\n");
    return 0;
}
