/* Named sub-database tests: independent key spaces, isolation, persistence,
 * cursors per database, and not-found behaviour. */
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
    strcpy(path, "/tmp/cairn-named-XXXXXX");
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

int main(void) {
    char path[64];
    cairn_db *db = open_tmp(path);

    /* populate two independent databases plus the unnamed main one */
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);

    cairn_dbi *users, *logs;
    assert(cairn_dbi_open(t, "users", CAIRN_CREATE, &users) == CAIRN_OK);
    assert(cairn_dbi_open(t, "logs", CAIRN_CREATE, &logs) == CAIRN_OK);

    for (int i = 0; i < 300; i++) {
        char k[16], v[24];
        sprintf(k, "id%04d", i);
        sprintf(v, "user-%d", i);
        assert(cairn_dbi_put(users, S(k), S(v), 0) == CAIRN_OK);
        sprintf(v, "log-entry-%d", i);
        assert(cairn_dbi_put(logs, S(k), S(v), 0) == CAIRN_OK);
    }
    /* same key, different value per database (isolation) */
    assert(cairn_dbi_put(users, S("shared"), S("U"), 0) == CAIRN_OK);
    assert(cairn_dbi_put(logs, S("shared"), S("L"), 0) == CAIRN_OK);
    /* and in the main database */
    assert(cairn_put(t, S("shared"), S("M"), 0) == CAIRN_OK);

    assert(cairn_dbi_close(users) == CAIRN_OK);
    assert(cairn_dbi_close(logs) == CAIRN_OK);
    assert(cairn_txn_commit(t) == CAIRN_OK);

    /* reopen and verify everything persisted and stayed isolated */
    cairn_close(db);
    assert(cairn_open(path, 0, NULL, &db) == CAIRN_OK);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    assert(cairn_dbi_open(t, "users", 0, &users) == CAIRN_OK);
    assert(cairn_dbi_open(t, "logs", 0, &logs) == CAIRN_OK);
    cairn_dbi *missing;
    assert(cairn_dbi_open(t, "nope", 0, &missing) == CAIRN_NOTFOUND);

    cairn_val g;
    assert(cairn_dbi_get(users, S("shared"), &g) == CAIRN_OK &&
           g.size == 1 && memcmp(g.data, "U", 1) == 0);
    assert(cairn_dbi_get(logs, S("shared"), &g) == CAIRN_OK &&
           memcmp(g.data, "L", 1) == 0);
    assert(cairn_get(t, S("shared"), &g) == CAIRN_OK &&
           memcmp(g.data, "M", 1) == 0);

    for (int i = 0; i < 300; i++) {
        char k[16], v[24];
        sprintf(k, "id%04d", i);
        sprintf(v, "user-%d", i);
        assert(cairn_dbi_get(users, S(k), &g) == CAIRN_OK);
        assert(g.size == strlen(v) && memcmp(g.data, v, g.size) == 0);
    }

    /* per-database ordered scan visits 301 entries (300 + "shared") */
    cairn_cursor *c;
    assert(cairn_dbi_cursor(users, &c) == CAIRN_OK);
    int n = 0;
    cairn_val ck, cv;
    for (cairn_rc rc = cairn_cursor_first(c, &ck, &cv); rc == CAIRN_OK;
         rc = cairn_cursor_next(c, &ck, &cv))
        n++;
    assert(n == 301);
    cairn_cursor_close(c);

    cairn_dbi_close(users);
    cairn_dbi_close(logs);
    cairn_txn_commit(t);

    /* delete from one database, confirm the other is untouched */
    cairn_txn_begin(db, 0, &t);
    cairn_dbi_open(t, "users", 0, &users);
    for (int i = 0; i < 300; i += 2) {
        char k[16];
        sprintf(k, "id%04d", i);
        assert(cairn_dbi_del(users, S(k)) == CAIRN_OK);
    }
    cairn_dbi_close(users);
    cairn_txn_commit(t);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_dbi_open(t, "users", 0, &users);
    cairn_dbi_open(t, "logs", 0, &logs);
    for (int i = 0; i < 300; i++) {
        char k[16];
        sprintf(k, "id%04d", i);
        cairn_rc ru = cairn_dbi_get(users, S(k), &g);
        cairn_rc rl = cairn_dbi_get(logs, S(k), &g);
        assert(rl == CAIRN_OK); /* logs untouched */
        assert(ru == (i % 2 == 0 ? CAIRN_NOTFOUND : CAIRN_OK));
    }
    cairn_dbi_close(users);
    cairn_dbi_close(logs);
    cairn_txn_commit(t);

    cairn_close(db);
    unlink(path);
    printf("test_named: OK\n");
    return 0;
}
