/* Open-flag behaviour: CREATE/EXCL, read-only opens, and missing files. */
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
    char path[64];
    strcpy(path, "/tmp/cairn-of2-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);

    /* opening a nonexistent file without CREATE fails */
    cairn_db *db;
    assert(cairn_open(path, 0, NULL, &db) == CAIRN_NOTFOUND);

    /* create it */
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, NULL, &db) == CAIRN_OK);
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    assert(cairn_put(t, S("k"), S("v"), 0) == CAIRN_OK);
    cairn_txn_commit(t);
    cairn_close(db);

    /* CREATE|EXCL on an existing file must fail */
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, NULL, &db) != CAIRN_OK);

    /* read-only open: writes are refused */
    assert(cairn_open(path, CAIRN_RDONLY, NULL, &db) == CAIRN_OK);
    assert(cairn_txn_begin(db, 0, &t) == CAIRN_OK); /* coerced to read-only */
    assert(cairn_put(t, S("x"), S("y"), 0) == CAIRN_READONLY);
    cairn_val g;
    assert(cairn_get(t, S("k"), &g) == CAIRN_OK);
    cairn_txn_commit(t);
    cairn_close(db);

    /* plain reopen read/write, data intact */
    assert(cairn_open(path, 0, NULL, &db) == CAIRN_OK);
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    assert(cairn_get(t, S("k"), &g) == CAIRN_OK && g.size == 1);
    cairn_txn_commit(t);
    cairn_close(db);

    unlink(path);
    printf("test_openflags: OK\n");
    return 0;
}
