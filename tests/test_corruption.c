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
    if (write(fd, img, len) != (ssize_t)len) {
        close(fd);
        unlink(path);
        return;
    }
    close(fd);

    cairn_db *db;
    if (cairn_open(path, CAIRN_RDONLY, NULL, &db) == CAIRN_OK) {
        cairn_check(db);
        cairn_txn *t;
        if (cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t) == CAIRN_OK) {
            cairn_cursor *c;
            if (cairn_cursor_open(t, &c) == CAIRN_OK) {
                cairn_val k, v;
                long steps = 0;
                for (cairn_rc rc = cairn_cursor_first(c, &k, &v);
                     rc == CAIRN_OK && steps < 100000;
                     rc = cairn_cursor_next(c, &k, &v))
                    steps++;
                cairn_cursor_close(c);
            }
            cairn_val g;
            cairn_get(t, S("k00100"), &g);
            cairn_get(t, S("BIG"), &g);
            cairn_txn_commit(t);
        }
        cairn_close(db);
    }
    unlink(path);
}

int main(void) {
    size_t len;
    uint8_t *base = build_base(&len);

    /* single-byte flips spread across the whole file */
    uint8_t *img = malloc(len);
    size_t step = len / 700 + 1;
    for (size_t off = 0; off < len; off += step) {
        memcpy(img, base, len);
        img[off] ^= 0xFF;
        exercise(img, len);
    }

    /* a few whole-page zero/0xFF wipes and length truncations */
    for (size_t pg = 0; pg * 512 < len; pg += 1) {
        memcpy(img, base, len);
        memset(img + pg * 512, 0, 512 < len - pg * 512 ? 512 : len - pg * 512);
        exercise(img, len);
    }
    for (size_t cut = 64; cut < len; cut += len / 20 + 1)
        exercise(base, cut);

    free(img);
    free(base);
    printf("test_corruption: OK\n");
    return 0;
}
