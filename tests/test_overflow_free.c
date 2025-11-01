/* Overflow page lifecycle: overwriting and deleting large values must free
 * their overflow chains so the file does not grow without bound. */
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

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-of-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_options o = {0};
    o.page_size = 512;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);

    uint8_t *buf = malloc(8000);
    memset(buf, 'q', 8000);

    /* establish a baseline with one large value */
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    cairn_val key = S("big");
    cairn_val val = {buf, 8000};
    assert(cairn_put(t, key, val, 0) == CAIRN_OK);
    cairn_txn_commit(t);
    uint64_t baseline = db->pager.page_count;

    /* overwrite the same key with a fresh large value many times; the old
     * overflow chain must be recycled each time */
    for (int i = 0; i < 30; i++) {
        cairn_txn_begin(db, 0, &t);
        memset(buf, 'a' + (i % 26), 8000);
        cairn_val v = {buf, 8000};
        assert(cairn_put(t, S("big"), v, 0) == CAIRN_OK);
        cairn_txn_commit(t);
    }
    assert(db->pager.page_count < baseline + 40); /* not 30 chains' worth */

    /* the latest value reads back correctly */
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_val g;
    assert(cairn_get(t, S("big"), &g) == CAIRN_OK && g.size == 8000);
    assert(((const uint8_t *)g.data)[0] == (uint8_t)('a' + (29 % 26)));
    cairn_txn_commit(t);

    /* deleting frees the chain; a later small insert reuses pages */
    cairn_txn_begin(db, 0, &t);
    assert(cairn_del(t, S("big")) == CAIRN_OK);
    cairn_txn_commit(t);
    uint64_t after_del = db->pager.page_count;

    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < 10; i++) {
        char k[16];
        sprintf(k, "s%d", i);
        assert(cairn_put(t, S(k), S("small"), 0) == CAIRN_OK);
    }
    cairn_txn_commit(t);
    assert(db->pager.page_count <= after_del + 2); /* reused freed pages */

    free(buf);
    cairn_close(db);
    unlink(path);
    printf("test_overflow_free: OK\n");
    return 0;
}
