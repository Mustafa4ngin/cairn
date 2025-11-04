/* Freelist reuse: repeatedly deleting and re-inserting overflow-heavy values
 * must recycle freed pages instead of growing the file without bound. */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ENTRIES 150
#define VALSZ 4000
#define ROUNDS 6

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static void put_round(cairn_db *db, int salt) {
    cairn_txn *t;
    assert(cairn_txn_begin(db, 0, &t) == CAIRN_OK);
    uint8_t *b = malloc(VALSZ);
    for (int i = 0; i < ENTRIES; i++) {
        memset(b, salt + i, VALSZ);
        char k[16];
        sprintf(k, "e%04d", i);
        cairn_val key = {k, strlen(k)}, val = {b, VALSZ};
        assert(cairn_put(t, key, val, 0) == CAIRN_OK);
    }
    free(b);
    assert(cairn_txn_commit(t) == CAIRN_OK);
}

static void del_round(cairn_db *db) {
    cairn_txn *t;
    assert(cairn_txn_begin(db, 0, &t) == CAIRN_OK);
    for (int i = 0; i < ENTRIES; i++) {
        char k[16];
        sprintf(k, "e%04d", i);
        assert(cairn_del(t, S(k)) == CAIRN_OK);
    }
    assert(cairn_txn_commit(t) == CAIRN_OK);
}

static void verify(cairn_db *db, int salt) {
    cairn_txn *t;
    assert(cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t) == CAIRN_OK);
    for (int i = 0; i < ENTRIES; i++) {
        char k[16];
        sprintf(k, "e%04d", i);
        cairn_val got;
        assert(cairn_get(t, S(k), &got) == CAIRN_OK);
        assert(got.size == VALSZ);
        assert(((uint8_t *)got.data)[0] == (uint8_t)(salt + i));
    }
    cairn_txn_commit(t);
}

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-fl-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);

    cairn_options o = {0};
    o.page_size = 512;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);

    put_round(db, 0);
    verify(db, 0);
    uint64_t baseline = db->pager.page_count;

    for (int r = 1; r <= ROUNDS; r++) {
        del_round(db);
        put_round(db, r * 7);
        verify(db, r * 7);
    }

    uint64_t after = db->pager.page_count;
    /* with freelist reuse the file must not grow proportionally to ROUNDS;
     * allow generous slack for trunk pages and tree reshaping */
    assert(after < baseline * 2);

    cairn_close(db);
    unlink(path);
    printf("test_freelist: OK (baseline=%llu after=%llu)\n",
           (unsigned long long)baseline, (unsigned long long)after);
    return 0;
}
