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

    for (int b = 0; b < NBATCH; b++) {
        cairn_txn *t;
        cairn_txn_begin(db, 0, &t);
        for (int op = 0; op < BATCH; op++) {
            int i = rand() % K;
            char kb[16];
            keyof(i, kb);
            if (rand() % 3 == 0) {
                cairn_del(t, S(kb));
                present[i] = 0;
            } else {
                unsigned s = ++counter;
                size_t n = valof(i, s, vb);
                cairn_val key = {kb, strlen(kb)}, val = {vb, n};
                assert(cairn_put(t, key, val, 0) == CAIRN_OK);
                present[i] = 1;
                vseed[i] = s;
            }
        }
        cairn_txn_commit(t);
        verify(db);

        if (b % 5 == 4) {
            cairn_close(db);
            assert(cairn_open(path, 0, NULL, &db) == CAIRN_OK);
            verify(db);
        }
        if (b % 7 == 6) {
            /* archive round-trip into a fresh database, verify the model */
            snprintf(arc, sizeof(arc), "%s.arc", path);
            unlink(arc);
            assert(cairn_archive_dump(db, arc) == CAIRN_OK);
            snprintf(path2, sizeof(path2), "%s.copy", path);
            unlink(path2);
            cairn_db *fresh;
            assert(cairn_open(path2, CAIRN_CREATE | CAIRN_EXCL, NULL, &fresh) ==
                   CAIRN_OK);
            assert(cairn_archive_load(fresh, arc) == CAIRN_OK);
            verify(fresh);
            cairn_close(fresh);
            unlink(path2);
            unlink(arc);
        }
    }

    /* final vacuum-copy and verify */
    snprintf(path2, sizeof(path2), "%s.vac", path);
    unlink(path2);
    cairn_close(db);
    assert(cairn_copy(path, path2) == CAIRN_OK);
    assert(cairn_open(path2, 0, NULL, &db) == CAIRN_OK);
    verify(db);
    cairn_close(db);

    unlink(path);
    unlink(path2);
    printf("test_property: OK (%d ops)\n", BATCH * NBATCH);
    return 0;
}
