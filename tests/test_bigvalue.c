/* Values straddling the inline/overflow boundary and very large values. */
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

static void check_size(cairn_db *db, size_t n) {
    uint8_t *buf = malloc(n ? n : 1);
    for (size_t i = 0; i < n; i++)
        buf[i] = (uint8_t)(i * 13 + n);
    char k[32];
    sprintf(k, "sz%zu", n);

    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    cairn_val key = {k, strlen(k)}, val = {buf, n};
    assert(cairn_put(t, key, val, 0) == CAIRN_OK);
    cairn_txn_commit(t);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_val g;
    assert(cairn_get(t, S(k), &g) == CAIRN_OK);
    assert(g.size == n);
    assert(n == 0 || memcmp(g.data, buf, n) == 0);
    cairn_txn_commit(t);
    free(buf);
}

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-bv-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_options o = {0};
    o.page_size = 4096; /* inline_max = (4096-12)/4 = 1021 */
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);

    /* straddle the inline/overflow boundary */
    size_t around[] = {0, 1, 1020, 1021, 1022, 1023, 2048};
    for (size_t i = 0; i < sizeof(around) / sizeof(around[0]); i++)
        check_size(db, around[i]);

    /* big multi-page values */
    check_size(db, 64 * 1024);
    check_size(db, 1024 * 1024);

    cairn_close(db);
    unlink(path);
    printf("test_bigvalue: OK\n");
    return 0;
}
