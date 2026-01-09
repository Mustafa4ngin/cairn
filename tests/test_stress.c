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
