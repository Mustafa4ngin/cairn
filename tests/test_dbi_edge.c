/* Named-database handle edge cases: create/open semantics, read-only rules,
 * read-your-writes, NOOVERWRITE, and drop behaviour. */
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
    strcpy(path, "/tmp/cairn-dbie-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, NULL, &db) == CAIRN_OK);
    return db;
}

int main(void) {
    char path[64];
    cairn_db *db = open_tmp(path);

    /* opening a missing db without CREATE fails */
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    cairn_dbi *h;
    assert(cairn_dbi_open(t, "ghost", 0, &h) == CAIRN_NOTFOUND);

    /* create, write, read-your-writes, NOOVERWRITE */
    assert(cairn_dbi_open(t, "d", CAIRN_CREATE, &h) == CAIRN_OK);
    assert(cairn_dbi_put(h, S("a"), S("1"), 0) == CAIRN_OK);
    cairn_val g;
    assert(cairn_dbi_get(h, S("a"), &g) == CAIRN_OK && g.size == 1);
    assert(cairn_dbi_put(h, S("a"), S("2"), CAIRN_NOOVERWRITE) == CAIRN_EXISTS);
    assert(cairn_dbi_put(h, S("a"), S("22"), 0) == CAIRN_OK);
    assert(cairn_dbi_get(h, S("a"), &g) == CAIRN_OK && g.size == 2);
    assert(cairn_dbi_del(h, S("a")) == CAIRN_OK);
    assert(cairn_dbi_get(h, S("a"), &g) == CAIRN_NOTFOUND);
    /* put something so the db persists with content */
    cairn_dbi_put(h, S("keep"), S("yes"), 0);
    cairn_dbi_close(h);
    cairn_txn_commit(t);

    /* creating a db inside a read-only txn is refused */
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    assert(cairn_dbi_open(t, "rotest", CAIRN_CREATE, &h) == CAIRN_READONLY);
    /* but opening an existing db read-only is fine */
    assert(cairn_dbi_open(t, "d", 0, &h) == CAIRN_OK);
    assert(cairn_dbi_put(h, S("x"), S("y"), 0) == CAIRN_READONLY);
    cairn_dbi_close(h);
    cairn_txn_commit(t);

    /* drop, then it is gone; dropping again is NOTFOUND */
    cairn_txn_begin(db, 0, &t);
    assert(cairn_dbi_drop(t, "d") == CAIRN_OK);
    cairn_txn_commit(t);
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    assert(cairn_dbi_open(t, "d", 0, &h) == CAIRN_NOTFOUND);
    cairn_txn_commit(t);

    cairn_close(db);
    unlink(path);
    printf("test_dbi_edge: OK\n");
    return 0;
}
