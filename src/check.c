/*
 * Integrity checker: a depth-bounded walk of the whole tree that validates
 * every structural invariant we rely on elsewhere. It is exposed as the public
 * cairn_check() and drives the `cairn check` CLI subcommand; it is also a
 * convenient way to force a full traversal of an untrusted file.
 */
#include "cairn_internal.h"

#include <stdlib.h>

#define CHECK_MAX_DEPTH 64

static cairn_rc check_overflow(cairn_txn *txn, uint32_t first, uint64_t vlen) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    size_t cap = cairn_overflow_capacity(psize);
    if (vlen > (uint64_t)p->page_count * cap)
        return CAIRN_CORRUPT;
    uint64_t pages = (vlen + cap - 1) / cap;
    uint32_t pgno = first;
    for (uint64_t i = 0; i < pages; i++) {
        if (pgno < CAIRN_FIRST_DATA_PAGE || pgno >= p->page_count)
            return CAIRN_CORRUPT;
        cairn_page *pg;
        cairn_rc rc = cairn_pager_get(p, pgno, &pg);
        if (rc != CAIRN_OK)
            return rc;
        if (node_type(pg->data) != CAIRN_PAGE_OVERFLOW) {
            cairn_pager_unref(p, pg);
            return CAIRN_CORRUPT;
        }
        uint32_t next = node_next(pg->data);
        cairn_pager_unref(p, pg);
        if (i + 1 < pages && (next < CAIRN_FIRST_DATA_PAGE))
            return CAIRN_CORRUPT;
        pgno = next;
    }
    return CAIRN_OK;
}

static cairn_rc check_node(cairn_txn *txn, uint32_t pgno, int depth,
                           uint64_t *budget) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    if (depth > CHECK_MAX_DEPTH)
        return CAIRN_CORRUPT;
    if (*budget == 0)
        return CAIRN_CORRUPT;
    (*budget)--;

    cairn_page *pg;
    cairn_rc rc = cairn_txn_page(txn, pgno, &pg);
    if (rc != CAIRN_OK)
        return rc;
    uint8_t type = node_type(pg->data);
    int n = node_ncells(pg->data);

    if (type == CAIRN_PAGE_LEAF) {
        const uint8_t *prev = NULL;
        uint32_t prevlen = 0;
        for (int i = 0; i < n; i++) {
            leaf_cell c;
            rc = node_get_leaf(pg->data, psize, i, &c);
            if (rc != CAIRN_OK)
                goto done;
            if (prev && cairn_key_cmp(prev, prevlen, c.key, c.key_len) >= 0) {
                rc = CAIRN_CORRUPT;
                goto done;
            }
            prev = c.key;
            prevlen = c.key_len;
            if (!(c.flags & CELL_FLAG_INLINE)) {
                rc = check_overflow(txn, c.overflow, c.stored_len);
                if (rc != CAIRN_OK)
                    goto done;
