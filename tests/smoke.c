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
