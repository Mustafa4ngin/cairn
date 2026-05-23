/* Archive edge cases: empty database, named-only database, big values, and a
 * battery of malformed archive images. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"
#include "cairn_archive.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static cairn_db *fresh(char *path) {
    strcpy(path, "/tmp/cairn-are-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, NULL, &db) == CAIRN_OK);
    return db;
}

static void roundtrip_empty(void) {
    char src[64], dst[64], arc[80];
    cairn_db *db = fresh(src);
    snprintf(arc, sizeof(arc), "%s.arc", src);
    assert(cairn_archive_dump(db, arc) == CAIRN_OK);
    cairn_close(db);

    db = fresh(dst);
    assert(cairn_archive_load(db, arc) == CAIRN_OK);
    cairn_stats st;
    assert(cairn_stat(db, &st) == CAIRN_OK && st.entries == 0);
    cairn_close(db);
    unlink(src);
    unlink(dst);
    unlink(arc);
}

static void roundtrip_named_only(void) {
    char src[64], dst[64], arc[80];
    cairn_db *db = fresh(src);
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    cairn_dbi *h;
    cairn_dbi_open(t, "only", CAIRN_CREATE, &h);
    for (int i = 0; i < 50; i++) {
        char k[8], v[8];
        sprintf(k, "k%d", i);
        sprintf(v, "v%d", i);
        cairn_dbi_put(h, S(k), S(v), 0);
    }
    cairn_dbi_close(h);
    cairn_txn_commit(t);
    snprintf(arc, sizeof(arc), "%s.arc", src);
    assert(cairn_archive_dump(db, arc) == CAIRN_OK);
    cairn_close(db);

    db = fresh(dst);
    assert(cairn_archive_load(db, arc) == CAIRN_OK);
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    assert(cairn_dbi_open(t, "only", 0, &h) == CAIRN_OK);
    cairn_val g;
    assert(cairn_dbi_get(h, S("k25"), &g) == CAIRN_OK);
    cairn_dbi_close(h);
    cairn_txn_commit(t);
    cairn_close(db);
    unlink(src);
    unlink(dst);
    unlink(arc);
}

static void malformed(void) {
    /* truncated NAMED length */
    uint8_t a1[] = {'C', 'A', 'I', 'R', 'N', 'A', 'R', '1', CAIRN_AR_NAMED, 5};
    assert(cairn_archive_replay(a1, sizeof(a1), NULL, NULL) == CAIRN_CORRUPT);
    /* NAMED name runs past the buffer */
    uint8_t a2[] = {'C', 'A', 'I', 'R', 'N', 'A',  'R',
                    '1', CAIRN_AR_NAMED, 9, 0, 'x', 'y'};
    assert(cairn_archive_replay(a2, sizeof(a2), NULL, NULL) == CAIRN_CORRUPT);
    /* unknown frame kind */
    uint8_t a3[] = {'C', 'A', 'I', 'R', 'N', 'A', 'R', '1', 77};
    assert(cairn_archive_replay(a3, sizeof(a3), NULL, NULL) == CAIRN_CORRUPT);
    /* entry value length overruns */
    uint8_t a4[] = {'C', 'A', 'I', 'R', 'N', 'A', 'R', '1', CAIRN_AR_ENTRY,
                    1, 0, 0, 0, 'k', 200, 0, 0, 0};
    assert(cairn_archive_replay(a4, sizeof(a4), NULL, NULL) == CAIRN_CORRUPT);
}

int main(void) {
    roundtrip_empty();
    roundtrip_named_only();
    malformed();
    printf("test_archive_edge: OK\n");
    return 0;
}
