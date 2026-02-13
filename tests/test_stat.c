/* cairn_stat reports entry counts, tree height and named-database counts. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-stat-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_options o = {0};
    o.page_size = 512;
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);

    cairn_stats st;
    assert(cairn_stat(db, &st) == CAIRN_OK);
    assert(st.page_size == 512 && st.entries == 0 && st.named_dbs == 0 &&
           st.depth == 0);

    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < 500; i++) {
        char k[16];
        sprintf(k, "k%05d", i);
        assert(cairn_put(t, S(k), S("value-data"), 0) == CAIRN_OK);
    }
    for (int d = 0; d < 3; d++) {
        char name[8];
        sprintf(name, "d%d", d);
        cairn_dbi *h;
        cairn_dbi_open(t, name, CAIRN_CREATE, &h);
        cairn_dbi_put(h, S("a"), S("1"), 0);
        cairn_dbi_close(h);
    }
    cairn_txn_commit(t);

    assert(cairn_stat(db, &st) == CAIRN_OK);
    assert(st.entries == 500);
    assert(st.named_dbs == 3);
    assert(st.depth >= 2); /* 500 keys at 512-byte pages need an interior level */
    assert(st.page_count > 2);

    /* deleting reduces the reported entry count */
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < 200; i++) {
        char k[16];
        sprintf(k, "k%05d", i);
        assert(cairn_del(t, S(k)) == CAIRN_OK);
    }
    cairn_txn_commit(t);
    assert(cairn_stat(db, &st) == CAIRN_OK);
    assert(st.entries == 300);

    cairn_close(db);
    unlink(path);
    printf("test_stat: OK\n");
    return 0;
}
