/* Archive dump/restore round-trip and rejection of malformed archives. */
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

static cairn_db *fresh(char *path, const char *tag) {
    sprintf(path, "/tmp/cairn-ar-%s-XXXXXX", tag);
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_options o = {0};
    o.page_size = 512;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);
    return db;
}

int main(void) {
    char src[64], dst[64], arc[80];
    cairn_db *db = fresh(src, "src");

    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < 300; i++) {
        char k[16], v[16];
        sprintf(k, "m%04d", i);
        sprintf(v, "val%d", i);
        cairn_put(t, S(k), S(v), 0);
    }
    uint8_t big[8000];
    memset(big, 'A', sizeof(big));
    cairn_val bk = S("big"), bv = {big, sizeof(big)};
    cairn_put(t, bk, bv, 0);

    cairn_dbi *idx;
    cairn_dbi_open(t, "index", CAIRN_CREATE, &idx);
    for (int i = 0; i < 150; i++) {
        char k[16], v[16];
        sprintf(k, "i%04d", i);
        sprintf(v, "x%d", i);
        cairn_dbi_put(idx, S(k), S(v), 0);
    }
    cairn_dbi_close(idx);
    cairn_txn_commit(t);

    snprintf(arc, sizeof(arc), "%s.arc", src);
    assert(cairn_archive_dump(db, arc) == CAIRN_OK);
    cairn_close(db);

    /* restore into a fresh database */
    db = fresh(dst, "dst");
    assert(cairn_archive_load(db, arc) == CAIRN_OK);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_val g;
    for (int i = 0; i < 300; i++) {
        char k[16], v[16];
        sprintf(k, "m%04d", i);
        sprintf(v, "val%d", i);
        assert(cairn_get(t, S(k), &g) == CAIRN_OK);
        assert(g.size == strlen(v) && memcmp(g.data, v, g.size) == 0);
    }
    assert(cairn_get(t, S("big"), &g) == CAIRN_OK && g.size == sizeof(big));
    cairn_dbi *idx2;
    assert(cairn_dbi_open(t, "index", 0, &idx2) == CAIRN_OK);
    for (int i = 0; i < 150; i++) {
        char k[16], v[16];
        sprintf(k, "i%04d", i);
        sprintf(v, "x%d", i);
        assert(cairn_dbi_get(idx2, S(k), &g) == CAIRN_OK);
        assert(g.size == strlen(v) && memcmp(g.data, v, g.size) == 0);
    }
    cairn_dbi_close(idx2);
    cairn_txn_commit(t);
    cairn_close(db);

    /* malformed archives are rejected */
    uint8_t bad_magic[16] = {0};
    assert(cairn_archive_replay(bad_magic, sizeof(bad_magic), NULL, NULL) ==
           CAIRN_CORRUPT);
    uint8_t no_end[] = {'C', 'A', 'I', 'R', 'N', 'A', 'R', '1', CAIRN_AR_MAIN};
    assert(cairn_archive_replay(no_end, sizeof(no_end), NULL, NULL) ==
           CAIRN_CORRUPT);
    uint8_t trunc_entry[] = {'C', 'A', 'I', 'R', 'N', 'A', 'R', '1',
                             CAIRN_AR_ENTRY, 5, 0, 0, 0}; /* klen=5, no key */
    assert(cairn_archive_replay(trunc_entry, sizeof(trunc_entry), NULL, NULL) ==
           CAIRN_CORRUPT);

    unlink(src);
    unlink(dst);
    unlink(arc);
    printf("test_archive: OK\n");
    return 0;
}
