/* Multiple independent cursors over the same read transaction. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define N 400

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-mc-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_options o = {0};
    o.page_size = 512;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);

    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < N; i++) {
        char k[16];
        sprintf(k, "k%05d", i);
        assert(cairn_put(t, S(k), S("v"), 0) == CAIRN_OK);
    }
    cairn_txn_commit(t);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_cursor *a, *b;
    assert(cairn_cursor_open(t, &a) == CAIRN_OK);
    assert(cairn_cursor_open(t, &b) == CAIRN_OK);

    cairn_val ka, va, kb, vb;
    /* A walks forward from the start, B walks forward from a seek; both must
     * see consistent, independent positions */
    assert(cairn_cursor_first(a, &ka, &va) == CAIRN_OK);
    assert(cairn_cursor_seek(b, S("k00200"), &kb, &vb) == CAIRN_OK);

    int ai = 0, bi = 200;
    for (int step = 0; step < 150; step++) {
        char want_a[16], want_b[16];
        sprintf(want_a, "k%05d", ai);
        sprintf(want_b, "k%05d", bi);
        assert(ka.size == strlen(want_a) && memcmp(ka.data, want_a, ka.size) == 0);
        assert(kb.size == strlen(want_b) && memcmp(kb.data, want_b, kb.size) == 0);
        assert(cairn_cursor_next(a, &ka, &va) == CAIRN_OK);
        assert(cairn_cursor_next(b, &kb, &vb) == CAIRN_OK);
        ai++;
        bi++;
    }

    /* B runs to the end while A stays put */
    int count = bi;
    while (cairn_cursor_next(b, &kb, &vb) == CAIRN_OK)
        count++;
    assert(count == N - 1); /* last index reached */

    /* A is unaffected and continues from where it was */
    char want_a[16];
    sprintf(want_a, "k%05d", ai);
    assert(ka.size == strlen(want_a) && memcmp(ka.data, want_a, ka.size) == 0);

    cairn_cursor_close(a);
    cairn_cursor_close(b);
    cairn_txn_commit(t);
    cairn_close(db);
    unlink(path);
    printf("test_multicursor: OK\n");
    return 0;
}
