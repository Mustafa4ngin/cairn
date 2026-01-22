/* The engine must work across the full range of supported page sizes. */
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

static void run(uint32_t ps) {
    char path[64];
    strcpy(path, "/tmp/cairn-ps-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);

    cairn_options o = {0};
    o.page_size = ps;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);

    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < 1000; i++) {
        char k[16], v[24];
        sprintf(k, "k%06d", i);
        sprintf(v, "value-%d", i);
        assert(cairn_put(t, S(k), S(v), 0) == CAIRN_OK);
    }
    /* a value larger than the page to force overflow regardless of geometry */
    uint8_t *big = malloc(ps * 3);
    memset(big, 'B', ps * 3);
    cairn_val bk = S("BIG"), bv = {big, ps * 3};
    assert(cairn_put(t, bk, bv, 0) == CAIRN_OK);
    cairn_txn_commit(t);

    /* reopen and verify via point lookups and a full scan */
    cairn_close(db);
    assert(cairn_open(path, 0, NULL, &db) == CAIRN_OK);
    assert(cairn_check(db) == CAIRN_OK);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    for (int i = 0; i < 1000; i++) {
        char k[16], v[24];
        sprintf(k, "k%06d", i);
        sprintf(v, "value-%d", i);
        cairn_val g;
        assert(cairn_get(t, S(k), &g) == CAIRN_OK);
        assert(g.size == strlen(v) && memcmp(g.data, v, g.size) == 0);
    }
    cairn_val g;
    assert(cairn_get(t, S("BIG"), &g) == CAIRN_OK && g.size == ps * 3);

    cairn_cursor *c;
    cairn_cursor_open(t, &c);
    cairn_val ck, cv;
    int n = 0;
    for (cairn_rc rc = cairn_cursor_first(c, &ck, &cv); rc == CAIRN_OK;
         rc = cairn_cursor_next(c, &ck, &cv))
        n++;
    assert(n == 1001);
    cairn_cursor_close(c);
    cairn_txn_commit(t);

    free(big);
    cairn_close(db);
    unlink(path);
}

int main(void) {
    uint32_t sizes[] = {512, 1024, 2048, 4096, 8192, 16384, 32768};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
        run(sizes[i]);
    printf("test_pagesizes: OK\n");
    return 0;
}
