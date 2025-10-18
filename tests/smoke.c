/* Exercises the engine end-to-end: splits, overflow values, cursors,
 * deletion and reopen. Built and run by `make test`. */
#include "cairn.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PATH "/tmp/cairn-smoke.db"
#define N 3000

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static void fill_key(char *buf, int i) { sprintf(buf, "key:%08d", i); }
static void fill_val(char *buf, int i) { sprintf(buf, "value-for-%d", i); }

int main(void) {
    remove(PATH);
    cairn_options opts = {0};
    opts.page_size = 512; /* small pages -> many splits */

    cairn_db *db;
    cairn_rc rc = cairn_open(PATH, CAIRN_CREATE, &opts, &db);
    assert(rc == CAIRN_OK);

    /* bulk insert */
    cairn_txn *txn;
    rc = cairn_txn_begin(db, 0, &txn);
    assert(rc == CAIRN_OK);
    for (int i = 0; i < N; i++) {
        char k[32], v[32];
        fill_key(k, i);
        fill_val(v, i);
        rc = cairn_put(txn, S(k), S(v), 0);
        assert(rc == CAIRN_OK);
    }
    /* one big value -> overflow chain */
    char *big = malloc(5000);
    memset(big, 'Z', 5000);
    cairn_val bigk = S("BIG");
    cairn_val bigv = {big, 5000};
    rc = cairn_put(txn, bigk, bigv, 0);
    assert(rc == CAIRN_OK);
    rc = cairn_txn_commit(txn);
    assert(rc == CAIRN_OK);

    /* point lookups */
    rc = cairn_txn_begin(db, CAIRN_TXN_RDONLY, &txn);
    assert(rc == CAIRN_OK);
    for (int i = 0; i < N; i++) {
        char k[32], v[32];
        fill_key(k, i);
        fill_val(v, i);
        cairn_val got;
        rc = cairn_get(txn, S(k), &got);
        assert(rc == CAIRN_OK);
        assert(got.size == strlen(v) && memcmp(got.data, v, got.size) == 0);
    }
    cairn_val got;
    rc = cairn_get(txn, bigk, &got);
    assert(rc == CAIRN_OK && got.size == 5000);
    assert(memcmp(got.data, big, 5000) == 0);

    /* ordered full scan via cursor */
    cairn_cursor *cur;
    rc = cairn_cursor_open(txn, &cur);
    assert(rc == CAIRN_OK);
    cairn_val ck, cv;
    int count = 0;
    char prev[64];
    prev[0] = 0;
    for (rc = cairn_cursor_first(cur, &ck, &cv); rc == CAIRN_OK;
         rc = cairn_cursor_next(cur, &ck, &cv)) {
        char cur_key[64];
        memcpy(cur_key, ck.data, ck.size);
        cur_key[ck.size] = 0;
        if (prev[0])
            assert(strcmp(prev, cur_key) < 0); /* strictly ascending */
        strcpy(prev, cur_key);
        count++;
    }
    assert(count == N + 1); /* all keys + BIG */
    cairn_cursor_close(cur);
    cairn_txn_commit(txn);

    /* delete half, verify */
    rc = cairn_txn_begin(db, 0, &txn);
    assert(rc == CAIRN_OK);
    for (int i = 0; i < N; i += 2) {
        char k[32];
        fill_key(k, i);
        rc = cairn_del(txn, S(k));
        assert(rc == CAIRN_OK);
    }
    rc = cairn_txn_commit(txn);
    assert(rc == CAIRN_OK);

    rc = cairn_txn_begin(db, CAIRN_TXN_RDONLY, &txn);
    for (int i = 0; i < N; i++) {
        char k[32];
        fill_key(k, i);
        cairn_val g;
        rc = cairn_get(txn, S(k), &g);
        if (i % 2 == 0)
            assert(rc == CAIRN_NOTFOUND);
        else
            assert(rc == CAIRN_OK);
    }
    cairn_txn_commit(txn);
    cairn_close(db);

    /* reopen, confirm persistence of surviving keys */
    rc = cairn_open(PATH, 0, NULL, &db);
    assert(rc == CAIRN_OK);
    rc = cairn_txn_begin(db, CAIRN_TXN_RDONLY, &txn);
    for (int i = 1; i < N; i += 2) {
        char k[32], v[32];
        fill_key(k, i);
        fill_val(v, i);
        cairn_val g;
        rc = cairn_get(txn, S(k), &g);
        assert(rc == CAIRN_OK);
        assert(g.size == strlen(v) && memcmp(g.data, v, g.size) == 0);
    }
    cairn_txn_commit(txn);
    cairn_close(db);

    free(big);
    remove(PATH);
    printf("smoke: OK (%d keys, splits+overflow+cursor+delete+reopen)\n", N);
    return 0;
}
