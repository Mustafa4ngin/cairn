/*
 * Ordered cursor. The cursor remembers its full root-to-leaf path in a stack of
 * frames, each pinning its page, so that movement across leaf boundaries can
 * ascend to a parent and descend into the adjacent subtree. Deletion can leave
 * empty leaves behind, so every move skips over leaves with no live cells.
 */
#include "cairn_internal.h"

#include <stdlib.h>
#include <string.h>

static uint32_t cur_psize(cairn_cursor *cur) {
    return cur->txn->db->pager.page_size;
}
static uint32_t cur_pgcount(cairn_cursor *cur) {
    return (uint32_t)cur->txn->db->pager.page_count;
}

static void cursor_clear(cairn_cursor *cur) {
    cairn_pager *p = &cur->txn->db->pager;
    for (int i = 0; i < cur->depth; i++)
        cairn_pager_unref(p, cur->stack[i].page);
    cur->depth = 0;
    cur->valid = false;
}

cairn_rc cairn_cursor_open(cairn_txn *txn, cairn_cursor **out) {
    if (!txn || txn->done || !out)
        return CAIRN_INVAL;
    cairn_cursor *cur = calloc(1, sizeof(*cur));
    if (!cur)
        return CAIRN_NOMEM;
    cur->txn = txn;
    cur->root = txn->root;
    cur->next = txn->cursors;
    txn->cursors = cur;
    *out = cur;
    return CAIRN_OK;
}

void cairn_cursor_close(cairn_cursor *cur) {
    if (!cur)
        return;
    cursor_clear(cur);
    /* unlink from the txn's cursor list */
    cairn_cursor **pp = &cur->txn->cursors;
    while (*pp) {
        if (*pp == cur) {
            *pp = cur->next;
            break;
        }
        pp = &(*pp)->next;
    }
    free(cur->key_buf);
    free(cur);
}

static cairn_rc push_frame(cairn_cursor *cur, uint32_t pgno, int index) {
    if (cur->depth > CAIRN_CURSOR_MAX_DEPTH)
        return CAIRN_CORRUPT;
    cairn_page *pg;
    cairn_rc rc = cairn_txn_page(cur->txn, pgno, &pg);
    if (rc != CAIRN_OK)
        return rc;
    cur->stack[cur->depth].pgno = pgno;
    cur->stack[cur->depth].page = pg;
    cur->stack[cur->depth].index = index;
    cur->depth++;
    return CAIRN_OK;
}

static void pop_frame(cairn_cursor *cur) {
    cur->depth--;
    cairn_pager_unref(&cur->txn->db->pager, cur->stack[cur->depth].page);
}

static cairn_rc child_at(cairn_cursor *cur, uint8_t *d, int child_idx,
                         uint32_t *child) {
    uint32_t psize = cur_psize(cur);
    int n = node_ncells(d);
    if (child_idx < n) {
        interior_cell c;
        cairn_rc rc = node_get_interior(d, psize, child_idx, &c);
        if (rc != CAIRN_OK)
            return rc;
        *child = c.child;
    } else {
        *child = node_rightmost(d);
    }
    if (*child < CAIRN_FIRST_DATA_PAGE || *child >= cur_pgcount(cur))
        return CAIRN_CORRUPT;
    return CAIRN_OK;
}

static cairn_rc descend_leftmost(cairn_cursor *cur, uint32_t pgno) {
    for (;;) {
        cairn_rc rc = push_frame(cur, pgno, 0);
        if (rc != CAIRN_OK)
            return rc;
        uint8_t *d = cur->stack[cur->depth - 1].page->data;
        if (node_type(d) == CAIRN_PAGE_LEAF)
            return CAIRN_OK;
        if (node_type(d) != CAIRN_PAGE_INTERIOR)
            return CAIRN_CORRUPT;
        uint32_t child;
        rc = child_at(cur, d, 0, &child);
        if (rc != CAIRN_OK)
            return rc;
        pgno = child;
    }
