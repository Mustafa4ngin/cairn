/* Randomized differential test: drive the engine with a mix of puts, deletes
 * and overflow-sized values while mirroring every change in an in-memory model,
 * then verify point lookups and ordered scans match. Reopens periodically to
 * exercise persistence. Deterministic (fixed seed). */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define K 800        /* key space */
#define BATCH 300
#define NBATCH 40
#define REOPEN_EVERY 8
#define MAXVAL 2200

static int present[K];
static unsigned vseed[K];
static int vbig[K];

static void key_of(int i, char *buf) { sprintf(buf, "s%05d", i); }

static size_t val_of(int i, unsigned seed, int big, char *buf) {
    if (big) {
        size_t len = 1200 + (seed % 900);
        for (size_t j = 0; j < len; j++)
            buf[j] = (char)('A' + ((i + seed + j) % 26));
        return len;
    }
    return (size_t)sprintf(buf, "v-%d-%u", i, seed);
}

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static cairn_db *reopen(cairn_db *db, const char *path) {
    if (db)
        cairn_close(db);
    cairn_db *n;
    assert(cairn_open(path, 0, NULL, &n) == CAIRN_OK);
    return n;
}

static void verify(cairn_db *db) {
    cairn_txn *t;
    assert(cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t) == CAIRN_OK);

    char kbuf[16], vbuf[MAXVAL];
    int live = 0;
    for (int i = 0; i < K; i++) {
        key_of(i, kbuf);
        cairn_val got;
        cairn_rc rc = cairn_get(t, S(kbuf), &got);
        if (present[i]) {
            assert(rc == CAIRN_OK);
            size_t want = val_of(i, vseed[i], vbig[i], vbuf);
            assert(got.size == want && memcmp(got.data, vbuf, want) == 0);
            live++;
        } else {
            assert(rc == CAIRN_NOTFOUND);
        }
    }

    /* ordered scan must visit exactly the live keys, ascending */
    cairn_cursor *c;
    cairn_cursor_open(t, &c);
    cairn_val k, v;
    int seen = 0, expect = 0;
    for (cairn_rc rc = cairn_cursor_first(c, &k, &v); rc == CAIRN_OK;
         rc = cairn_cursor_next(c, &k, &v)) {
        while (expect < K && !present[expect])
            expect++;
        assert(expect < K);
        key_of(expect, kbuf);
        assert(k.size == strlen(kbuf) && memcmp(k.data, kbuf, k.size) == 0);
        expect++;
        seen++;
    }
    assert(seen == live);
    cairn_cursor_close(c);
    cairn_txn_commit(t);
}

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-stress-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);

    cairn_options o = {0};
    o.page_size = 512;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);

    srand(20240611u);
    unsigned counter = 0;
    char vbuf[MAXVAL];

    for (int b = 0; b < NBATCH; b++) {
        cairn_txn *t;
        assert(cairn_txn_begin(db, 0, &t) == CAIRN_OK);
        for (int op = 0; op < BATCH; op++) {
            int i = rand() % K;
            char kbuf[16];
            key_of(i, kbuf);
            if (rand() % 3 == 2) {
                cairn_rc rc = cairn_del(t, S(kbuf));
                assert(rc == CAIRN_OK || rc == CAIRN_NOTFOUND);
                present[i] = 0;
            } else {
                unsigned seed = ++counter;
                int big = (rand() % 20 == 0);
                size_t len = val_of(i, seed, big, vbuf);
                cairn_val key = {kbuf, strlen(kbuf)}, val = {vbuf, len};
                assert(cairn_put(t, key, val, 0) == CAIRN_OK);
                present[i] = 1;
                vseed[i] = seed;
                vbig[i] = big;
            }
        }
        assert(cairn_txn_commit(t) == CAIRN_OK);

        verify(db);
        if (b % REOPEN_EVERY == REOPEN_EVERY - 1)
            db = reopen(db, path);
    }

    cairn_close(db);
    unlink(path);
    printf("test_stress: OK (%d ops over %d batches)\n", BATCH * NBATCH, NBATCH);
    return 0;
}
