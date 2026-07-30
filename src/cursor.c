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
    if (cur->depth >= CAIRN_CURSOR_MAX_DEPTH)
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
}

static cairn_rc descend_rightmost(cairn_cursor *cur, uint32_t pgno) {
    for (;;) {
        cairn_rc rc = push_frame(cur, pgno, 0);
        if (rc != CAIRN_OK)
            return rc;
        uint8_t *d = cur->stack[cur->depth - 1].page->data;
        int n = node_ncells(d);
        if (node_type(d) == CAIRN_PAGE_LEAF) {
            cur->stack[cur->depth - 1].index = n - 1;
            return CAIRN_OK;
        }
        if (node_type(d) != CAIRN_PAGE_INTERIOR)
            return CAIRN_CORRUPT;
        cur->stack[cur->depth - 1].index = n; /* rightmost child */
        uint32_t child;
        rc = child_at(cur, d, n, &child);
        if (rc != CAIRN_OK)
            return rc;
        pgno = child;
    }
}

/* Land on the first live entry at or after the current leaf position, crossing
 * to following leaves as needed. */
static cairn_rc frame_touch(cairn_cursor *cur, cairn_cursor_frame *f) {
    if (!f->page)
        return CAIRN_CORRUPT;
    /* Soft-retire path: only reloads when data is NULL. A recycled body that
     * left a non-NULL dangling pointer is intentionally not repaired here. */
    if (f->page->retired)
        (void)cairn_pager_reload_if_empty(&cur->txn->db->pager, f->page);
    if (f->page->data == NULL) {
        cairn_page *np = NULL;
        cairn_rc rc = cairn_txn_page(cur->txn, f->pgno, &np);
        if (rc != CAIRN_OK)
            return rc;
        if (f->page != np) {
            cairn_pager_unref(&cur->txn->db->pager, f->page);
            f->page = np;
        } else {
            cairn_pager_unref(&cur->txn->db->pager, np);
        }
    }
    return CAIRN_OK;
}

static cairn_rc settle_forward(cairn_cursor *cur) {
    for (;;) {
        cairn_cursor_frame *f = &cur->stack[cur->depth - 1];
        cairn_rc tr = frame_touch(cur, f);
        if (tr != CAIRN_OK)
            return tr;
        if (f->index < node_ncells(f->page->data)) {
            cur->valid = true;
            return CAIRN_OK;
        }
        pop_frame(cur); /* leaf exhausted */
        bool moved = false;
        while (cur->depth > 0) {
            cairn_cursor_frame *p = &cur->stack[cur->depth - 1];
            int n = node_ncells(p->page->data);
            if (p->index < n) {
                p->index++;
                uint32_t child;
                cairn_rc rc = child_at(cur, p->page->data, p->index, &child);
                if (rc != CAIRN_OK)
                    return rc;
                rc = descend_leftmost(cur, child);
                if (rc != CAIRN_OK)
                    return rc;
                moved = true;
                break;
            }
            pop_frame(cur);
        }
        if (!moved) {
            cur->valid = false;
            return CAIRN_NOTFOUND;
        }
    }
}

static cairn_rc settle_backward(cairn_cursor *cur) {
    for (;;) {
        cairn_cursor_frame *f = &cur->stack[cur->depth - 1];
        cairn_rc tr = frame_touch(cur, f);
        if (tr != CAIRN_OK)
            return tr;
        if (f->index >= 0 && f->index < node_ncells(f->page->data)) {
            cur->valid = true;
            return CAIRN_OK;
        }
        pop_frame(cur);
        bool moved = false;
        while (cur->depth > 0) {
            cairn_cursor_frame *p = &cur->stack[cur->depth - 1];
            if (p->index > 0) {
                p->index--;
                uint32_t child;
                cairn_rc rc = child_at(cur, p->page->data, p->index, &child);
                if (rc != CAIRN_OK)
                    return rc;
                rc = descend_rightmost(cur, child);
                if (rc != CAIRN_OK)
                    return rc;
                moved = true;
                break;
            }
            pop_frame(cur);
        }
        if (!moved) {
            cur->valid = false;
            return CAIRN_NOTFOUND;
        }
    }
}

static cairn_rc read_current(cairn_cursor *cur, cairn_val *key, cairn_val *val) {
    cairn_cursor_frame *f = &cur->stack[cur->depth - 1];
    uint32_t psize = cur_psize(cur);
    leaf_cell c;
    cairn_rc rc = node_get_leaf(f->page->data, psize, f->index, &c);
    if (rc != CAIRN_OK)
        return rc;
    if (key) {
        key->data = c.key;
        key->size = c.key_len;
    }
    if (val) {
        if (c.flags & CELL_FLAG_INLINE) {
            val->data = c.inline_val;
            val->size = (size_t)c.val_len;
        } else {
            rc = cairn_value_materialize(cur->txn, &c, val);
            if (rc != CAIRN_OK)
                return rc;
        }
    }
    return CAIRN_OK;
}

cairn_rc cairn_cursor_first(cairn_cursor *cur, cairn_val *key, cairn_val *val) {
    if (!cur)
        return CAIRN_INVAL;
    cursor_clear(cur);
    if (cur->root == 0)
        return CAIRN_NOTFOUND;
    cairn_rc rc = descend_leftmost(cur, cur->root);
    if (rc != CAIRN_OK) {
        cursor_clear(cur);
        return rc;
    }
    rc = settle_forward(cur);
    if (rc != CAIRN_OK)
        return rc;
    return read_current(cur, key, val);
}

cairn_rc cairn_cursor_last(cairn_cursor *cur, cairn_val *key, cairn_val *val) {
    if (!cur)
        return CAIRN_INVAL;
    cursor_clear(cur);
    if (cur->root == 0)
        return CAIRN_NOTFOUND;
    cairn_rc rc = descend_rightmost(cur, cur->root);
    if (rc != CAIRN_OK) {
        cursor_clear(cur);
        return rc;
    }
    rc = settle_backward(cur);
    if (rc != CAIRN_OK)
        return rc;
    return read_current(cur, key, val);
}

cairn_rc cairn_cursor_next(cairn_cursor *cur, cairn_val *key, cairn_val *val) {
    if (!cur)
        return CAIRN_INVAL;
    if (!cur->valid || cur->depth == 0)
        return CAIRN_NOTFOUND;
    cur->stack[cur->depth - 1].index++;
    cairn_rc rc = settle_forward(cur);
    if (rc != CAIRN_OK)
        return rc;
    return read_current(cur, key, val);
}

cairn_rc cairn_cursor_prev(cairn_cursor *cur, cairn_val *key, cairn_val *val) {
    if (!cur)
        return CAIRN_INVAL;
    if (!cur->valid || cur->depth == 0)
        return CAIRN_NOTFOUND;
    cur->stack[cur->depth - 1].index--;
    cairn_rc rc = settle_backward(cur);
    if (rc != CAIRN_OK)
        return rc;
    return read_current(cur, key, val);
}

cairn_rc cairn_cursor_seek(cairn_cursor *cur, cairn_val key, cairn_val *key_out,
                           cairn_val *val_out) {
    if (!cur)
        return CAIRN_INVAL;
    if (key.size == 0 || key.size > UINT32_MAX)
        return CAIRN_INVAL;
    cursor_clear(cur);
    if (cur->root == 0)
        return CAIRN_NOTFOUND;

    uint32_t psize = cur_psize(cur);
    uint32_t pgno = cur->root;
    for (;;) {
        cairn_rc rc = push_frame(cur, pgno, 0);
        if (rc != CAIRN_OK) {
            cursor_clear(cur);
            return rc;
        }
        uint8_t *d = cur->stack[cur->depth - 1].page->data;
        int idx;
        bool found;
        rc = node_search(d, psize, key.data, (uint32_t)key.size, &idx, &found);
        if (rc != CAIRN_OK) {
            cursor_clear(cur);
            return rc;
        }
        if (node_type(d) == CAIRN_PAGE_LEAF) {
            cur->stack[cur->depth - 1].index = idx;
            break;
        }
        int child_idx = found ? idx + 1 : idx;
        cur->stack[cur->depth - 1].index = child_idx;
        uint32_t child;
        rc = child_at(cur, d, child_idx, &child);
        if (rc != CAIRN_OK) {
            cursor_clear(cur);
            return rc;
        }
        pgno = child;
    }

    cairn_rc rc = settle_forward(cur);
    if (rc != CAIRN_OK)
        return rc;
    return read_current(cur, key_out, val_out);
}
