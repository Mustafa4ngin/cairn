/*
 * cairn_bench - a tiny throughput benchmark: sequential insert, random point
 * lookups, and a full ordered scan. Reports operations per second for each.
 *
 *   cairn_bench <file> <count>
 */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: cairn_bench <file> <count>\n");
        return 2;
    }
    long count = atol(argv[2]);
    if (count <= 0)
        count = 100000;

    remove(argv[1]);
    cairn_db *db;
    cairn_options o = {0};
    o.page_size = 4096;
    if (cairn_open(argv[1], CAIRN_CREATE | CAIRN_EXCL, &o, &db) != CAIRN_OK) {
        fprintf(stderr, "open failed\n");
        return 1;
    }

    /* sequential insert */
    double t0 = now();
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    char k[32], v[64];
    for (long i = 0; i < count; i++) {
        sprintf(k, "key:%012ld", i);
        sprintf(v, "value:%ld:padding-padding", i);
        if (cairn_put(t, S(k), S(v), 0) != CAIRN_OK) {
            fprintf(stderr, "put failed at %ld\n", i);
            return 1;
        }
    }
    cairn_txn_commit(t);
    double t1 = now();
    printf("insert: %ld ops in %.3fs  = %.0f ops/s\n", count, t1 - t0,
           count / (t1 - t0));

    /* random gets */
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    t0 = now();
    long hits = 0;
    unsigned seed = 12345;
    for (long i = 0; i < count; i++) {
        seed = seed * 1103515245u + 12345u;
        long idx = (long)(seed % (unsigned long)count);
        sprintf(k, "key:%012ld", idx);
        cairn_val got;
        if (cairn_get(t, S(k), &got) == CAIRN_OK)
            hits++;
    }
    t1 = now();
    printf("get:    %ld ops in %.3fs  = %.0f ops/s (%ld hits)\n", count,
           t1 - t0, count / (t1 - t0), hits);

    /* full scan */
    cairn_cursor *c;
    cairn_cursor_open(t, &c);
    t0 = now();
    long n = 0;
    cairn_val ck, cv;
    for (cairn_rc rc = cairn_cursor_first(c, &ck, &cv); rc == CAIRN_OK;
         rc = cairn_cursor_next(c, &ck, &cv))
        n++;
    t1 = now();
    printf("scan:   %ld rows in %.3fs = %.0f rows/s\n", n, t1 - t0,
           n / (t1 - t0));
    cairn_cursor_close(c);
    cairn_txn_commit(t);

    cairn_close(db);
    remove(argv[1]);
    return 0;
}
