/* Node layer edge cases: interior fill/edit, deletion reclaim, and a battery of
 * malformed-page rejections. */
#include "cairn_internal.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PS 4096

static void test_interior_fill(void) {
    uint8_t *pg = calloc(1, PS);
    node_init(pg, CAIRN_PAGE_INTERIOR, PS);
    node_set_rightmost(pg, 1);

    int n = 0;
    for (;; n++) {
        char k[24];
        sprintf(k, "sep%08d", n);
        int idx;
        bool found;
        node_search(pg, PS, k, strlen(k), &idx, &found);
        if (node_insert_interior(pg, PS, idx, k, strlen(k),
                                 (uint32_t)(n + 2)) != CAIRN_OK)
            break;
    }
    assert(n > 20);

    /* every separator parses and is ordered, and its child is intact */
    const uint8_t *prev = NULL;
    uint32_t plen = 0;
    for (int i = 0; i < node_ncells(pg); i++) {
        interior_cell c;
        assert(node_get_interior(pg, PS, i, &c) == CAIRN_OK);
        if (prev)
            assert(cairn_key_cmp(prev, plen, c.key, c.key_len) < 0);
        prev = c.key;
        plen = c.key_len;
    }

    /* rewrite child pointers in place, then read them back */
    for (int i = 0; i < node_ncells(pg); i++)
        assert(node_set_interior_child(pg, PS, i, (uint32_t)(1000 + i)) ==
               CAIRN_OK);
    for (int i = 0; i < node_ncells(pg); i++) {
        interior_cell c;
        assert(node_get_interior(pg, PS, i, &c) == CAIRN_OK);
        assert(c.child == (uint32_t)(1000 + i));
    }
    free(pg);
}

static void test_delete_reclaim(void) {
    uint8_t *pg = calloc(1, PS);
    node_init(pg, CAIRN_PAGE_LEAF, PS);
    /* fill, delete all, refill far more than once to force compaction reuse */
    for (int round = 0; round < 5; round++) {
        int n = 0;
        for (;; n++) {
            char k[24], v[40];
            sprintf(k, "r%dk%08d", round, n);
