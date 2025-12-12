/* WAL tests: writer/replay round-trip, commit-prefix semantics, rejection of
 * torn frames, and file recovery into a pager. */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PS 512

typedef struct {
    uint32_t pgnos[64];
    int n;
} recorder;

static cairn_rc record(void *ctx, uint32_t pgno, const uint8_t *page,
                       uint32_t page_size) {
    recorder *r = ctx;
    assert(page_size == PS);
    (void)page;
    r->pgnos[r->n++] = pgno;
    return CAIRN_OK;
}

static uint8_t *slurp(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    off_t sz = lseek(fd, 0, SEEK_END);
    uint8_t *buf = malloc((size_t)sz);
    size_t got = 0;
    while (got < (size_t)sz) {
        ssize_t n = pread(fd, buf + got, (size_t)sz - got, (off_t)got);
        assert(n > 0);
        got += (size_t)n;
    }
    close(fd);
    *len = (size_t)sz;
    return buf;
}

static void fill(uint8_t *d, uint32_t pgno) {
    for (uint32_t i = 0; i < PS; i++)
        d[i] = (uint8_t)(pgno * 7 + i);
}

static void build_wal(const char *path, int commit_last) {
    cairn_wal_writer w;
    assert(cairn_wal_writer_open(&w, path, PS, 0xABCDEFull) == CAIRN_OK);
    uint8_t page[PS];
    for (uint32_t pgno = 5; pgno <= 7; pgno++) {
        fill(page, pgno);
        int commit = (pgno == 7) ? commit_last : 0;
        assert(cairn_wal_writer_frame(&w, pgno, page, commit) == CAIRN_OK);
    }
    assert(cairn_wal_writer_close(&w) == CAIRN_OK);
}

static void test_roundtrip(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-wal-XXXXXX");
    int fd = mkstemp(path);
    close(fd);
    build_wal(path, 1);

    size_t len;
    uint8_t *buf = slurp(path, &len);
    recorder r = {{0}, 0};
    assert(cairn_wal_replay(buf, len, record, &r) == CAIRN_OK);
    assert(r.n == 3);
    assert(r.pgnos[0] == 5 && r.pgnos[1] == 6 && r.pgnos[2] == 7);
    free(buf);
    unlink(path);
}

static void test_no_commit(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-wal-XXXXXX");
    int fd = mkstemp(path);
    close(fd);
