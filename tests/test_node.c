/* Unit tests for the node (page) layer: cell insertion/lookup/deletion,
 * ordering, free-space accounting, compaction, and rejection of malformed
 * pages. */
#include "cairn_internal.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PS 4096

static int find_index(const uint8_t *pg, const char *key) {
    int idx;
    bool found;
    cairn_rc rc = node_search(pg, PS, key, (uint32_t)strlen(key), &idx, &found);
    assert(rc == CAIRN_OK);
    return idx;
}

static void test_leaf_basic(void) {
    uint8_t *pg = calloc(1, PS);
    node_init(pg, CAIRN_PAGE_LEAF, PS);
    assert(node_type(pg) == CAIRN_PAGE_LEAF);
    assert(node_ncells(pg) == 0);

    const char *keys[] = {"banana", "apple", "cherry", "date", "elderberry"};
    for (size_t i = 0; i < 5; i++) {
        int idx = find_index(pg, keys[i]);
        char val[32];
        sprintf(val, "v=%s", keys[i]);
        cairn_rc rc = node_insert_leaf(pg, PS, idx, keys[i],
                                       (uint32_t)strlen(keys[i]), val,
                                       strlen(val), true, 0, false, 0);
        assert(rc == CAIRN_OK);
    }
    assert(node_ncells(pg) == 5);

    /* cells must be stored in ascending key order */
    const uint8_t *prev = NULL;
    uint32_t plen = 0;
    for (int i = 0; i < 5; i++) {
        leaf_cell c;
        assert(node_get_leaf(pg, PS, i, &c) == CAIRN_OK);
        if (prev)
            assert(cairn_key_cmp(prev, plen, c.key, c.key_len) < 0);
        prev = c.key;
        plen = c.key_len;
        assert(c.flags & CELL_FLAG_INLINE);
    }

    /* exact lookups */
    int idx;
    bool found;
    assert(node_search(pg, PS, "cherry", 6, &idx, &found) == CAIRN_OK);
    assert(found);
    assert(node_search(pg, PS, "coconut", 7, &idx, &found) == CAIRN_OK);
    assert(!found);

    /* delete and confirm it is gone */
    node_delete(pg, PS, idx > 0 ? idx - 1 : 0);
    assert(node_ncells(pg) == 4);

    free(pg);
}

static void test_leaf_fill_and_compact(void) {
    uint8_t *pg = calloc(1, PS);
    node_init(pg, CAIRN_PAGE_LEAF, PS);

    /* insert until the page is full */
    int n = 0;
    for (;; n++) {
        char k[16], v[64];
        sprintf(k, "k%06d", n);
        memset(v, 'x', 50);
        v[50] = 0;
        int idx = find_index(pg, k);
        cairn_rc rc =
            node_insert_leaf(pg, PS, idx, k, strlen(k), v, 50, true, 0, false, 0);
        if (rc == CAIRN_FULL)
            break;
        assert(rc == CAIRN_OK);
    }
    assert(n > 10);

    /* delete every other cell, creating fragmentation, then insert again so
     * compaction has to run to reclaim it */
    for (int i = node_ncells(pg) - 1; i >= 0; i -= 2)
        node_delete(pg, PS, i);

    int inserted = 0;
