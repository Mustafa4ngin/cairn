/* Store lz-compressed values in the database and round-trip them back. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"
#include "cairn_lz.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

/* a reproducible, compressible payload for entry i */
static size_t make_payload(int i, uint8_t *buf, size_t cap) {
    size_t n = 200 + (size_t)(i * 137) % (cap - 200);
    for (size_t j = 0; j < n; j++)
        buf[j] = (uint8_t)((i + j / 11) % 17);
    return n;
}

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-lzdb-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, NULL, &db) == CAIRN_OK);

    uint8_t raw[20000];

    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < 200; i++) {
        size_t n = make_payload(i, raw, sizeof(raw));
        uint8_t *comp;
        size_t clen;
        assert(cairn_lz_compress(raw, n, &comp, &clen) == CAIRN_OK);
        char k[16];
        sprintf(k, "doc%04d", i);
        cairn_val key = {k, strlen(k)}, val = {comp, clen};
        assert(cairn_put(t, key, val, 0) == CAIRN_OK);
        free(comp);
    }
    cairn_txn_commit(t);

    cairn_close(db);
    assert(cairn_open(path, 0, NULL, &db) == CAIRN_OK);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    for (int i = 0; i < 200; i++) {
        char k[16];
        sprintf(k, "doc%04d", i);
        cairn_val g;
        assert(cairn_get(t, S(k), &g) == CAIRN_OK);
        uint8_t *dec;
        size_t dlen;
        assert(cairn_lz_decompress(g.data, g.size, &dec, &dlen) == CAIRN_OK);
        size_t n = make_payload(i, raw, sizeof(raw));
        assert(dlen == n && memcmp(dec, raw, n) == 0);
        free(dec);
    }
    cairn_txn_commit(t);
    cairn_close(db);
    unlink(path);
    printf("test_lz_db: OK\n");
    return 0;
}
