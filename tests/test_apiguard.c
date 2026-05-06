/* Public API argument validation: bad arguments are rejected with CAIRN_INVAL
 * (or the appropriate status) rather than crashing. */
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
    /* open validation */
    cairn_db *db;
    assert(cairn_open(NULL, 0, NULL, &db) == CAIRN_INVAL);
    assert(cairn_open("/tmp/does-not-exist-xyzzy", 0, NULL, &db) ==
           CAIRN_NOTFOUND);

    /* txn / op validation on NULL handles */
    cairn_txn *tt;
    assert(cairn_txn_begin(NULL, 0, &tt) == CAIRN_INVAL);
    assert(cairn_txn_commit(NULL) == CAIRN_INVAL);
    cairn_txn_abort(NULL); /* must not crash */
    cairn_cursor_close(NULL);

    char path[64];
    strcpy(path, "/tmp/cairn-guard-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, NULL, &db) == CAIRN_OK);

    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);

    cairn_val empty = {NULL, 0};
    cairn_val g;
    assert(cairn_get(t, empty, &g) == CAIRN_INVAL); /* zero-length key */
    assert(cairn_put(t, empty, S("v"), 0) == CAIRN_INVAL);
    assert(cairn_del(t, empty) == CAIRN_INVAL);
    assert(cairn_get(NULL, S("k"), &g) == CAIRN_INVAL);
    assert(cairn_get(t, S("k"), NULL) == CAIRN_INVAL);

    /* a value of exactly the inline maximum still works */
    uint32_t ps = 4096;
    size_t inline_max = (ps - 12) / 4;
    char *buf = malloc(inline_max + 1);
    memset(buf, 'm', inline_max + 1);
    cairn_val k = S("inlinemax"), v = {buf, inline_max};
    assert(cairn_put(t, k, v, 0) == CAIRN_OK);
    assert(cairn_get(t, k, &g) == CAIRN_OK && g.size == inline_max);
    /* one byte more spills to overflow and still works */
    cairn_val v2 = {buf, inline_max + 1};
    assert(cairn_put(t, S("over"), v2, 0) == CAIRN_OK);
    assert(cairn_get(t, S("over"), &g) == CAIRN_OK && g.size == inline_max + 1);
    free(buf);

    cairn_txn_commit(t);

    /* dbi validation */
    cairn_txn_begin(db, 0, &t);
    cairn_dbi *h;
    assert(cairn_dbi_open(t, NULL, 0, &h) == CAIRN_INVAL);
    assert(cairn_dbi_close(NULL) == CAIRN_OK);
    cairn_txn_commit(t);

    /* strerror covers every code */
    for (int rc = 0; rc >= -11; rc--)
        assert(cairn_strerror((cairn_rc)rc) != NULL);

    cairn_close(db);
    unlink(path);
    printf("test_apiguard: OK\n");
    return 0;
}
