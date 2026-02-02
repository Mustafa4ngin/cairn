/* The integrity checker must accept a healthy database and reject one whose
 * on-disk structure has been tampered with. */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PS 512

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-check-XXXXXX");
    int fd = mkstemp(path);
    close(fd);
    unlink(path);

    cairn_options o = {0};
    o.page_size = PS;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < 400; i++) {
        char k[16], v[16];
        sprintf(k, "k%05d", i);
        sprintf(v, "v%d", i);
        assert(cairn_put(t, S(k), S(v), 0) == CAIRN_OK);
    }
    cairn_txn_commit(t);
    uint64_t pages = db->pager.page_count;
    cairn_close(db);

    /* a healthy database checks out */
    assert(cairn_open(path, CAIRN_RDONLY, NULL, &db) == CAIRN_OK);
    assert(cairn_check(db) == CAIRN_OK);
    cairn_close(db);

    /* find an interior page and point its rightmost child out of range */
    int dfd = open(path, O_RDWR);
    assert(dfd >= 0);
    uint8_t page[PS];
    int corrupted = -1;
    for (uint32_t pgno = CAIRN_FIRST_DATA_PAGE; pgno < pages; pgno++) {
        assert(pread(dfd, page, PS, (off_t)pgno * PS) == PS);
        if (node_type(page) == CAIRN_PAGE_INTERIOR) {
            uint8_t bad[4] = {0xFF, 0xFF, 0xFF, 0xFF};
            assert(pwrite(dfd, bad, 4, (off_t)pgno * PS + INTERIOR_RIGHTMOST_OFF) ==
                   4);
            corrupted = (int)pgno;
            break;
        }
    }
    close(dfd);
    assert(corrupted >= 0); /* the tree had at least one interior page */

    /* the checker now rejects it */
    assert(cairn_open(path, CAIRN_RDONLY, NULL, &db) == CAIRN_OK);
    assert(cairn_check(db) == CAIRN_CORRUPT);
    cairn_close(db);

    unlink(path);
    printf("test_check: OK\n");
    return 0;
}
