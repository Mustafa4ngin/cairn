/* Key ordering: cursor iteration must match the engine's comparator
 * (memcmp of the shared prefix, then shorter key first), including keys with
 * embedded NUL and high bytes. */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define N 64

static uint8_t keys[N][8];
static uint32_t klens[N];

static int cmp_idx(const void *a, const void *b) {
    int i = *(const int *)a, j = *(const int *)b;
    return cairn_key_cmp(keys[i], klens[i], keys[j], klens[j]);
}

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-ko-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, NULL, &db) == CAIRN_OK);

    /* build a set of distinct binary keys of varied lengths */
    unsigned s = 99;
    int count = 0;
    for (int i = 0; i < N; i++) {
        uint32_t len = 1 + (s = s * 1103515245u + 12345u, (s >> 28)) % 6;
        for (uint32_t b = 0; b < len; b++)
            keys[count][b] = (uint8_t)((s = s * 69069u + 1) >> 24);
        klens[count] = len;
        /* skip accidental duplicates to keep the model simple */
        int dup = 0;
        for (int j = 0; j < count; j++)
            if (klens[j] == len && memcmp(keys[j], keys[count], len) == 0)
                dup = 1;
        if (!dup)
            count++;
    }

    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < count; i++) {
        cairn_val k = {keys[i], klens[i]};
        char v[16];
        sprintf(v, "%d", i);
        assert(cairn_put(t, k, (cairn_val){v, strlen(v)}, 0) == CAIRN_OK);
    }
    cairn_txn_commit(t);

    /* sorted model */
    int order[N];
    for (int i = 0; i < count; i++)
        order[i] = i;
    qsort(order, count, sizeof(int), cmp_idx);

    /* cursor scan must follow the model order exactly */
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_cursor *c;
    cairn_cursor_open(t, &c);
    cairn_val k, v;
    int pos = 0;
    for (cairn_rc rc = cairn_cursor_first(c, &k, &v); rc == CAIRN_OK;
         rc = cairn_cursor_next(c, &k, &v)) {
        int want = order[pos];
        assert(k.size == klens[want] && memcmp(k.data, keys[want], k.size) == 0);
        pos++;
    }
    assert(pos == count);
    cairn_cursor_close(c);
    cairn_txn_commit(t);

    cairn_close(db);
    unlink(path);
    printf("test_keyorder: OK (%d keys)\n", count);
    return 0;
}
