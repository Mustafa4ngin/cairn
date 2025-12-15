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
    build_wal(path, 0); /* no frame flagged commit */

    size_t len;
    uint8_t *buf = slurp(path, &len);
    recorder r = {{0}, 0};
    assert(cairn_wal_replay(buf, len, record, &r) == CAIRN_OK);
    assert(r.n == 0); /* nothing durable */
    free(buf);
    unlink(path);
}

static void test_torn_header(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-wal-XXXXXX");
    int fd = mkstemp(path);
    close(fd);
    build_wal(path, 1);

    size_t len;
    uint8_t *buf = slurp(path, &len);
    /* corrupt the first frame's page image so its CRC fails; replay must stop
     * at the very first frame and apply nothing */
    buf[CAIRN_WAL_HDR_SIZE + CAIRN_WAL_FRAME_HDR + 3] ^= 0xFF;
    recorder r = {{0}, 0};
    assert(cairn_wal_replay(buf, len, record, &r) == CAIRN_OK);
    assert(r.n == 0);
    free(buf);
    unlink(path);
}

static void test_bad_magic(void) {
    uint8_t junk[CAIRN_WAL_HDR_SIZE + 16];
    memset(junk, 0, sizeof(junk));
    recorder r = {{0}, 0};
    assert(cairn_wal_replay(junk, sizeof(junk), record, &r) == CAIRN_CORRUPT);
    assert(cairn_wal_replay(junk, 4, record, &r) == CAIRN_CORRUPT); /* short */
}

static void test_recover_file(void) {
    /* a small backing file of zeroed pages */
    char db[64];
    strcpy(db, "/tmp/cairn-walrec-XXXXXX");
    int fd = mkstemp(db);
    assert(ftruncate(fd, PS * 8) == 0);

    char wal[80];
    snprintf(wal, sizeof(wal), "%s-wal", db);
    cairn_wal_writer w;
    assert(cairn_wal_writer_open(&w, wal, PS, 0x99ull) == CAIRN_OK);
    uint8_t page[PS];
    fill(page, 3);
    assert(cairn_wal_writer_frame(&w, 3, page, 1) == CAIRN_OK);
    assert(cairn_wal_writer_close(&w) == CAIRN_OK);

    cairn_pager p;
    assert(cairn_pager_open(&p, fd, PS, 8, false, 16) == CAIRN_OK);
    assert(cairn_wal_recover_file(&p, wal) == CAIRN_OK);

    cairn_page *pg;
    assert(cairn_pager_get(&p, 3, &pg) == CAIRN_OK);
    uint8_t expect[PS];
    fill(expect, 3);
    assert(memcmp(pg->data, expect, PS) == 0);
    cairn_pager_unref(&p, pg);

    /* the log is removed after a successful recovery */
    assert(access(wal, F_OK) != 0);

    cairn_pager_close(&p);
    close(fd);
    unlink(db);
}

int main(void) {
    test_roundtrip();
    test_no_commit();
    test_torn_header();
    test_bad_magic();
    test_recover_file();
    printf("test_wal: OK\n");
    return 0;
}
