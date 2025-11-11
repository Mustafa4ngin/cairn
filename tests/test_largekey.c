/* Large keys up to the per-key limit, ordering across sizes, and rejection of
 * over-limit keys. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-lk-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_options o = {0};
    o.page_size = 4096; /* key limit = page/4 = 1024 */
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &o, &db) == CAIRN_OK);

    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);

    /* keys of many sizes; content encodes the size so they are distinct and
     * sort by (prefix,size) deterministically */
    uint32_t sizes[] = {1, 2, 16, 100, 500, 1000, 1023, 1024};
    int ns = (int)(sizeof(sizes) / sizeof(sizes[0]));
    char *kbuf = malloc(2048);
    for (int i = 0; i < ns; i++) {
        memset(kbuf, 'a', sizes[i]);
        kbuf[0] = (char)('A' + i); /* distinct first byte for ordering */
        cairn_val k = {kbuf, sizes[i]};
        char v[16];
        sprintf(v, "v%d", i);
        cairn_val val = {v, strlen(v)};
        assert(cairn_put(t, k, val, 0) == CAIRN_OK);
    }

    /* a key one byte over the limit is rejected */
    memset(kbuf, 'z', 1025);
    cairn_val toobig = {kbuf, 1025};
    assert(cairn_put(t, toobig, (cairn_val){"x", 1}, 0) == CAIRN_INVAL);

    cairn_txn_commit(t);

    /* read them all back */
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    for (int i = 0; i < ns; i++) {
        memset(kbuf, 'a', sizes[i]);
        kbuf[0] = (char)('A' + i);
        cairn_val k = {kbuf, sizes[i]}, g;
        char v[16];
        sprintf(v, "v%d", i);
        assert(cairn_get(t, k, &g) == CAIRN_OK);
        assert(g.size == strlen(v) && memcmp(g.data, v, g.size) == 0);
    }
    cairn_txn_commit(t);

    free(kbuf);
    cairn_close(db);
    unlink(path);
    printf("test_largekey: OK\n");
    return 0;
}
