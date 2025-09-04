/* Meta-page validation: a database with corrupted meta pages must be rejected
 * at open, while corruption confined to the non-live meta slot is tolerated. */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void make_db(const char *path) {
    cairn_options o = {0};
    o.page_size = 4096;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    cairn_val k = {"hello", 5}, v = {"world", 5};
    cairn_put(t, k, v, 0);
    cairn_txn_commit(t);
    cairn_close(db);
}

static void poke(const char *path, off_t off, const void *buf, size_t n) {
    int fd = open(path, O_WRONLY);
    assert(fd >= 0);
    assert(pwrite(fd, buf, n, off) == (ssize_t)n);
    close(fd);
}

static int try_open(const char *path) {
    cairn_db *db;
    cairn_rc rc = cairn_open(path, CAIRN_RDONLY, NULL, &db);
    if (rc == CAIRN_OK)
        cairn_close(db);
    return rc;
}

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-meta-XXXXXX");
    int fd = mkstemp(path);
    close(fd);
    unlink(path);

    /* baseline opens cleanly */
    make_db(path);
    assert(try_open(path) == CAIRN_OK);

    /* zeroing meta A's magic makes the page size impossible to recover */
    uint8_t zero[8] = {0};
    poke(path, 0, zero, 8);
    assert(try_open(path) == CAIRN_CORRUPT);

    /* rebuild, then corrupt only meta B (the non-live slot at offset page_size):
     * meta A still bootstraps the page size and is selected */
    unlink(path);
    make_db(path);
    uint8_t flip[1];
    int rfd = open(path, O_RDONLY);
    assert(pread(rfd, flip, 1, 4096 + 20) == 1);
    close(rfd);
    flip[0] ^= 0xFF;
    poke(path, 4096 + 20, flip, 1);
    assert(try_open(path) == CAIRN_OK);

    /* a file truncated below two pages is rejected */
    unlink(path);
    make_db(path);
    assert(truncate(path, 100) == 0);
    assert(try_open(path) == CAIRN_CORRUPT);

    unlink(path);
    printf("test_meta: OK\n");
    return 0;
}
