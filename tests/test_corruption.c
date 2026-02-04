/* Deterministic robustness check: systematically corrupt bytes of a real
 * database file and confirm that opening, checking and scanning it never
 * crashes (it must fail cleanly instead). Complements the fuzzers. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static uint8_t *build_base(size_t *len_out) {
    char path[64];
    strcpy(path, "/tmp/cairn-corrbase-XXXXXX");
    int fd = mkstemp(path);
    close(fd);
    unlink(path);
    cairn_options o = {0};
    o.page_size = 512;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < 400; i++) {
        char k[16], v[16];
        sprintf(k, "k%05d", i);
        sprintf(v, "val-%d", i);
        cairn_put(t, S(k), S(v), 0);
    }
    uint8_t big[6000];
    memset(big, 'Z', sizeof(big));
    cairn_val bk = S("BIG"), bv = {big, sizeof(big)};
    cairn_put(t, bk, bv, 0);
    cairn_txn_commit(t);
    cairn_close(db);

    int rfd = open(path, O_RDONLY);
    off_t sz = lseek(rfd, 0, SEEK_END);
    uint8_t *buf = malloc((size_t)sz);
    assert(pread(rfd, buf, (size_t)sz, 0) == (ssize_t)sz);
    close(rfd);
    unlink(path);
    *len_out = (size_t)sz;
    return buf;
}

/* exercise an arbitrary file image without crashing */
static void exercise(const uint8_t *img, size_t len) {
    char path[64];
    strcpy(path, "/tmp/cairn-corr-XXXXXX");
    int fd = mkstemp(path);
    if (fd < 0)
        return;
