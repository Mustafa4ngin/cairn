/* Many named databases: creation, isolation, drop, and persistence. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NDB 150

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-mn-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_options o = {0};
    o.page_size = 512;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);

    /* create NDB databases, each holding the same keys with db-specific values */
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int d = 0; d < NDB; d++) {
        char name[16];
        sprintf(name, "db%03d", d);
        cairn_dbi *h;
        assert(cairn_dbi_open(t, name, CAIRN_CREATE, &h) == CAIRN_OK);
        for (int i = 0; i < 10; i++) {
            char k[8], v[16];
            sprintf(k, "k%d", i);
            sprintf(v, "%d-%d", d, i);
            assert(cairn_dbi_put(h, S(k), S(v), 0) == CAIRN_OK);
        }
        cairn_dbi_close(h);
    }
    cairn_txn_commit(t);

    /* reopen; verify isolation across all databases */
    cairn_close(db);
    assert(cairn_open(path, 0, NULL, &db) == CAIRN_OK);
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    for (int d = 0; d < NDB; d++) {
        char name[16];
        sprintf(name, "db%03d", d);
        cairn_dbi *h;
        assert(cairn_dbi_open(t, name, 0, &h) == CAIRN_OK);
        for (int i = 0; i < 10; i++) {
            char k[8], v[16];
            sprintf(k, "k%d", i);
            sprintf(v, "%d-%d", d, i);
            cairn_val g;
            assert(cairn_dbi_get(h, S(k), &g) == CAIRN_OK);
            assert(g.size == strlen(v) && memcmp(g.data, v, g.size) == 0);
        }
        cairn_dbi_close(h);
    }
    cairn_txn_commit(t);

    /* drop the even-numbered databases */
    cairn_txn_begin(db, 0, &t);
    for (int d = 0; d < NDB; d += 2) {
        char name[16];
        sprintf(name, "db%03d", d);
        assert(cairn_dbi_drop(t, name) == CAIRN_OK);
    }
    cairn_txn_commit(t);

    cairn_close(db);
    assert(cairn_open(path, 0, NULL, &db) == CAIRN_OK);
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    for (int d = 0; d < NDB; d++) {
        char name[16];
        sprintf(name, "db%03d", d);
        cairn_dbi *h;
        cairn_rc rc = cairn_dbi_open(t, name, 0, &h);
        if (d % 2 == 0) {
            assert(rc == CAIRN_NOTFOUND);
        } else {
            assert(rc == CAIRN_OK);
            cairn_val g;
            assert(cairn_dbi_get(h, S("k5"), &g) == CAIRN_OK);
            cairn_dbi_close(h);
        }
    }
    cairn_txn_commit(t);
    cairn_close(db);
    unlink(path);

    printf("test_many_named: OK\n");
    return 0;
}
