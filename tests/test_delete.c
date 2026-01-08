/* Deletion: emptying the tree collapses it back to an empty root, freed pages
 * are reused on re-insertion, and partial deletes keep the tree consistent. */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define N 2000

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static cairn_db *open_tmp(char *path) {
    strcpy(path, "/tmp/cairn-del-XXXXXX");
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

static void insert_all(cairn_db *db) {
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < N; i++) {
        char k[16], v[24];
        sprintf(k, "k%06d", i);
        sprintf(v, "value-%d", i);
        assert(cairn_put(t, S(k), S(v), 0) == CAIRN_OK);
    }
    cairn_txn_commit(t);
}

int main(void) {
    char path[64];
    cairn_db *db = open_tmp(path);

    insert_all(db);
    uint64_t p1 = db->pager.page_count;
    assert(db->working.root != 0); /* multi-page tree exists */

    /* delete everything; the tree must collapse to an empty root */
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < N; i++) {
        char k[16];
        sprintf(k, "k%06d", i);
        assert(cairn_del(t, S(k)) == CAIRN_OK);
    }
    cairn_txn_commit(t);
    assert(db->working.root == 0); /* fully collapsed */

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_cursor *c;
    cairn_cursor_open(t, &c);
    cairn_val k, v;
    assert(cairn_cursor_first(c, &k, &v) == CAIRN_NOTFOUND);
    cairn_cursor_close(c);
    cairn_txn_commit(t);

    /* re-insert; freed pages should be recycled rather than the file doubling */
    insert_all(db);
    uint64_t p2 = db->pager.page_count;
    assert(p2 <= p1 + p1 / 2);

    /* delete in reverse, then verify a fresh full set reads back */
    cairn_txn_begin(db, 0, &t);
    for (int i = N - 1; i >= 0; i--) {
        char kk[16];
        sprintf(kk, "k%06d", i);
        assert(cairn_del(t, S(kk)) == CAIRN_OK);
    }
    cairn_txn_commit(t);
    assert(db->working.root == 0);

    insert_all(db);
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    for (int i = 0; i < N; i++) {
        char kk[16], vv[24];
        sprintf(kk, "k%06d", i);
        sprintf(vv, "value-%d", i);
        cairn_val g;
        assert(cairn_get(t, S(kk), &g) == CAIRN_OK);
        assert(g.size == strlen(vv) && memcmp(g.data, vv, g.size) == 0);
    }
    cairn_txn_commit(t);

    cairn_close(db);
    unlink(path);
    printf("test_delete: OK (p1=%llu p2=%llu)\n", (unsigned long long)p1,
           (unsigned long long)p2);
    return 0;
}
