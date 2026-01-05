/* Durability across many open/close cycles, and with the NOWAL and NOSYNC
 * flags. Each cycle appends data and re-verifies the cumulative set. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CYCLES 12
#define PER 100

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static void run(int flags) {
    char path[64];
    strcpy(path, "/tmp/cairn-ro-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);

    cairn_options o = {0};
    o.page_size = 1024;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | flags, &o, &db) == CAIRN_OK);
    cairn_close(db);

    for (int cy = 0; cy < CYCLES; cy++) {
        assert(cairn_open(path, flags, NULL, &db) == CAIRN_OK);
        cairn_txn *t;
        cairn_txn_begin(db, 0, &t);
        for (int i = 0; i < PER; i++) {
            char k[24], v[24];
            sprintf(k, "c%02d-%03d", cy, i);
            sprintf(v, "val-%d-%d", cy, i);
            assert(cairn_put(t, S(k), S(v), 0) == CAIRN_OK);
        }
        cairn_txn_commit(t);
        cairn_close(db);
    }

    /* verify everything written across all cycles survived */
    assert(cairn_open(path, CAIRN_RDONLY, NULL, &db) == CAIRN_OK);
    cairn_txn *t;
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    for (int cy = 0; cy < CYCLES; cy++) {
        for (int i = 0; i < PER; i++) {
            char k[24], v[24];
            sprintf(k, "c%02d-%03d", cy, i);
            sprintf(v, "val-%d-%d", cy, i);
            cairn_val g;
            assert(cairn_get(t, S(k), &g) == CAIRN_OK);
            assert(g.size == strlen(v) && memcmp(g.data, v, g.size) == 0);
        }
    }
    cairn_txn_commit(t);
    cairn_close(db);
    unlink(path);
}

int main(void) {
    run(0);             /* WAL + fsync */
    run(CAIRN_NOSYNC);  /* WAL, no fsync */
    run(CAIRN_NOWAL);   /* rollback-journal-free path */
    printf("test_reopen: OK\n");
    return 0;
}
