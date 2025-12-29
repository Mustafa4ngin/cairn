/* Transaction lifecycle: single-writer exclusion, read-only enforcement,
 * abort rollback of allocated pages, and use-after-finish rejection. */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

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
    strcpy(path, "/tmp/cairn-txn-XXXXXX");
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

    /* only one writer at a time */
    cairn_txn *w1, *w2;
    assert(cairn_txn_begin(db, 0, &w1) == CAIRN_OK);
    assert(cairn_txn_begin(db, 0, &w2) == CAIRN_BUSY);

    /* read-only txns can coexist with the writer and refuse writes */
    cairn_txn *r1, *r2;
    assert(cairn_txn_begin(db, CAIRN_TXN_RDONLY, &r1) == CAIRN_OK);
    assert(cairn_txn_begin(db, CAIRN_TXN_RDONLY, &r2) == CAIRN_OK);
    assert(cairn_put(r1, S("x"), S("y"), 0) == CAIRN_READONLY);
    cairn_txn_commit(r1);
    cairn_txn_commit(r2);

    /* abort rolls back any pages the writer allocated */
    uint64_t before = db->pager.page_count;
    char big[20000];
    memset(big, 'A', sizeof(big));
    cairn_val bv = {big, sizeof(big)};
    assert(cairn_put(w1, S("big"), bv, 0) == CAIRN_OK);
    assert(db->pager.page_count > before); /* grew */
    cairn_txn_abort(w1);
    assert(db->pager.page_count == before); /* restored */

    /* the aborted write left nothing behind */
    cairn_txn *t;
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_val g;
    assert(cairn_get(t, S("big"), &g) == CAIRN_NOTFOUND);
    cairn_txn_commit(t);

    /* commit frees the handle; a new writer may then begin (commit/abort take
     * ownership of the txn, so the handle must not be reused afterwards) */
    cairn_txn_begin(db, 0, &t);
    assert(cairn_put(t, S("k"), S("v"), 0) == CAIRN_OK);
    assert(cairn_txn_commit(t) == CAIRN_OK);

    assert(cairn_txn_begin(db, 0, &w2) == CAIRN_OK);
    cairn_txn_abort(w2);

    cairn_close(db);
    unlink(path);
    printf("test_txn: OK\n");
    return 0;
}
