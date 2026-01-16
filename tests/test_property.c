/* Property test: drive the main database with random operations against a
 * model, and periodically reopen, vacuum-copy, and archive round-trip the data,
 * verifying the model holds after each. Deterministic. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"
#include "cairn_archive.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define K 1000
#define BATCH 200
#define NBATCH 30

static int present[K];
static unsigned vseed[K];

static void keyof(int i, char *b) { sprintf(b, "p%05d", i); }
static size_t valof(int i, unsigned s, char *b) {
    return (size_t)sprintf(b, "v-%d-%u", i, s);
}
static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static void verify(cairn_db *db) {
    cairn_txn *t;
    assert(cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t) == CAIRN_OK);
    char kb[16], vb[32];
    for (int i = 0; i < K; i++) {
        keyof(i, kb);
        cairn_val g;
        cairn_rc rc = cairn_get(t, S(kb), &g);
        if (present[i]) {
            assert(rc == CAIRN_OK);
            size_t n = valof(i, vseed[i], vb);
            assert(g.size == n && memcmp(g.data, vb, n) == 0);
        } else {
            assert(rc == CAIRN_NOTFOUND);
        }
    }
    cairn_txn_commit(t);
}

int main(void) {
    char path[64], path2[80], arc[80];
    strcpy(path, "/tmp/cairn-prop-XXXXXX");
    int fd = mkstemp(path);
    close(fd);
    unlink(path);

    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, NULL, &db) == CAIRN_OK);

    srand(424242u);
    unsigned counter = 0;
    char vb[32];
