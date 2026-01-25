/* Crash recovery: a leftover write-ahead log must be replayed on the next open,
 * advancing the database to the committed state the WAL describes. We simulate
 * the crash by building a WAL beside an old database from the pages of a newer
 * one, then opening the old database and checking it caught up. */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PS 512

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static void make_db(const char *path, const char *kval, int extra) {
    cairn_options o = {0};
    o.page_size = PS;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    assert(cairn_put(t, S("k"), S(kval), 0) == CAIRN_OK);
    for (int i = 0; i < 20; i++) {
        char kk[16], vv[16];
        sprintf(kk, "n%03d", i);
        sprintf(vv, "%s%d", kval, i);
        assert(cairn_put(t, S(kk), S(vv), 0) == CAIRN_OK);
    }
    if (extra)
        assert(cairn_put(t, S("z-extra"), S("present"), 0) == CAIRN_OK);
    assert(cairn_txn_commit(t) == CAIRN_OK);
    cairn_close(db);
}

int main(void) {
    char a[64], b[64], wal[80];
    strcpy(a, "/tmp/cairn-recA-XXXXXX");
    int fda = mkstemp(a);
    close(fda);
    unlink(a);
    strcpy(b, "/tmp/cairn-recB-XXXXXX");
    int fdb = mkstemp(b);
    close(fdb);
    unlink(b);

    /* old state (v1) and the newer state (v2 + an extra key) */
    make_db(a, "v1", 0);
    make_db(b, "v2", 1);

    /* fabricate a WAL beside A carrying every page of B */
    int bf = open(b, O_RDONLY);
    assert(bf >= 0);
    struct stat st;
    fstat(bf, &st);
    uint32_t pages = (uint32_t)(st.st_size / PS);
    assert(pages >= CAIRN_FIRST_DATA_PAGE);

    snprintf(wal, sizeof(wal), "%s-wal", a);
    cairn_wal_writer w;
    assert(cairn_wal_writer_open(&w, wal, PS, 0x1357ull) == CAIRN_OK);
    uint8_t page[PS];
    for (uint32_t pgno = 0; pgno < pages; pgno++) {
        assert(pread(bf, page, PS, (off_t)pgno * PS) == PS);
        assert(cairn_wal_writer_frame(&w, pgno, page, pgno == pages - 1) ==
               CAIRN_OK);
    }
    assert(cairn_wal_writer_close(&w) == CAIRN_OK);
    close(bf);

    /* opening A read/write must replay the WAL and advance A to B's state */
    cairn_db *db;
    assert(cairn_open(a, 0, NULL, &db) == CAIRN_OK);
    cairn_txn *t;
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_val g;
    assert(cairn_get(t, S("k"), &g) == CAIRN_OK);
    assert(g.size == 2 && memcmp(g.data, "v2", 2) == 0); /* advanced to v2 */
    assert(cairn_get(t, S("z-extra"), &g) == CAIRN_OK);   /* new key present */
    cairn_txn_commit(t);
    cairn_close(db);

    /* the WAL is consumed */
    assert(access(wal, F_OK) != 0);

    unlink(a);
    unlink(b);
    printf("test_recovery: OK\n");
    return 0;
}
