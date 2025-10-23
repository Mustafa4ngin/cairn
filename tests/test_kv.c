/* Public-API behaviour tests: overwrite, NOOVERWRITE, inline<->overflow
 * transitions, empty and binary values, read-your-writes, and abort. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static cairn_db *open_tmp(char *path) {
    strcpy(path, "/tmp/cairn-kv-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, NULL, &db) == CAIRN_OK);
    return db;
}

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static void test_overwrite_and_nooverwrite(void) {
    char path[64];
    cairn_db *db = open_tmp(path);
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);

    assert(cairn_put(t, S("k"), S("one"), 0) == CAIRN_OK);
    assert(cairn_put(t, S("k"), S("two"), CAIRN_NOOVERWRITE) == CAIRN_EXISTS);
    cairn_val g;
    assert(cairn_get(t, S("k"), &g) == CAIRN_OK);
    assert(g.size == 3 && memcmp(g.data, "one", 3) == 0);

    assert(cairn_put(t, S("k"), S("three"), 0) == CAIRN_OK);
    assert(cairn_get(t, S("k"), &g) == CAIRN_OK);
    assert(g.size == 5 && memcmp(g.data, "three", 5) == 0);

    cairn_txn_commit(t);
    cairn_close(db);
    unlink(path);
}

static void test_inline_overflow_transition(void) {
    char path[64];
    cairn_db *db = open_tmp(path);
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);

    char big[4000];
    memset(big, 'B', sizeof(big));
    cairn_val bigv = {big, sizeof(big)};

    assert(cairn_put(t, S("x"), S("tiny"), 0) == CAIRN_OK); /* inline */
    assert(cairn_put(t, S("x"), bigv, 0) == CAIRN_OK);      /* -> overflow */
    cairn_val g;
    assert(cairn_get(t, S("x"), &g) == CAIRN_OK);
    assert(g.size == sizeof(big) && memcmp(g.data, big, sizeof(big)) == 0);

    assert(cairn_put(t, S("x"), S("tiny again"), 0) == CAIRN_OK); /* shrink */
    assert(cairn_get(t, S("x"), &g) == CAIRN_OK);
    assert(g.size == 10 && memcmp(g.data, "tiny again", 10) == 0);

    cairn_txn_commit(t);
    cairn_close(db);
    unlink(path);
}

static void test_empty_and_binary(void) {
    char path[64];
    cairn_db *db = open_tmp(path);
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);

    cairn_val empty = {"", 0};
    assert(cairn_put(t, S("empty"), empty, 0) == CAIRN_OK);
    cairn_val g;
    assert(cairn_get(t, S("empty"), &g) == CAIRN_OK);
    assert(g.size == 0);

    /* keys and values containing embedded NUL bytes */
    const char kb[5] = {'a', 0, 'b', 0, 'c'};
    const char vb[4] = {0, 1, 0, 2};
    cairn_val k = {kb, 5}, v = {vb, 4};
    assert(cairn_put(t, k, v, 0) == CAIRN_OK);
    assert(cairn_get(t, k, &g) == CAIRN_OK);
    assert(g.size == 4 && memcmp(g.data, vb, 4) == 0);

    cairn_txn_commit(t);
    cairn_close(db);
    unlink(path);
}

static void test_missing_and_limits(void) {
    char path[64];
    cairn_db *db = open_tmp(path);
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);

    cairn_val g;
    assert(cairn_get(t, S("nope"), &g) == CAIRN_NOTFOUND);
    assert(cairn_del(t, S("nope")) == CAIRN_NOTFOUND);

    /* a key larger than a quarter page is rejected */
    char *huge = malloc(4000);
    memset(huge, 'k', 4000);
    cairn_val hk = {huge, 4000};
    assert(cairn_put(t, hk, S("v"), 0) == CAIRN_INVAL);
    free(huge);

    cairn_txn_commit(t);
    cairn_close(db);
    unlink(path);
}

static void test_abort(void) {
    char path[64];
    cairn_db *db = open_tmp(path);

    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    assert(cairn_put(t, S("ghost"), S("data"), 0) == CAIRN_OK);
    cairn_val g;
    assert(cairn_get(t, S("ghost"), &g) == CAIRN_OK); /* read-your-writes */
    cairn_txn_abort(t);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    assert(cairn_get(t, S("ghost"), &g) == CAIRN_NOTFOUND);
    cairn_txn_commit(t);

    cairn_close(db);
    unlink(path);
}

int main(void) {
    test_overwrite_and_nooverwrite();
    test_inline_overflow_transition();
    test_empty_and_binary();
    test_missing_and_limits();
    test_abort();
    printf("test_kv: OK\n");
    return 0;
}
