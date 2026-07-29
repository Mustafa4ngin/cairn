/*
 * Transaction-scoped page management: allocation from the freelist (falling
 * back to growing the file), returning pages to the freelist, and the scratch
 * buffer used to reassemble spilled values. The freelist is a singly linked
 * list of trunk pages; each trunk holds a count followed by that many free page
 * numbers (see docs/DESIGN.md).
 */
#include "cairn_internal.h"

#include <stdlib.h>
#include <string.h>

#define TRUNK_COUNT_OFF PAGE_HDR_SIZE
#define TRUNK_ENTRY_OFF (PAGE_HDR_SIZE + 4)

static size_t trunk_capacity(uint32_t page_size) {
    return (page_size - TRUNK_ENTRY_OFF) / 4;
}

cairn_rc cairn_txn_page(cairn_txn *txn, uint32_t pgno, cairn_page **out) {
    if (pgno < CAIRN_FIRST_DATA_PAGE)
        return CAIRN_CORRUPT;
    return cairn_pager_get(&txn->db->pager, pgno, out);
}

cairn_rc cairn_txn_alloc(cairn_txn *txn, cairn_page **out) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;

    if (txn->freelist_head != 0) {
        cairn_page *trunk;
        cairn_rc rc = cairn_pager_get(p, txn->freelist_head, &trunk);
        if (rc != CAIRN_OK)
            return rc;
        uint8_t *t = trunk->data;
        if (node_type(t) != CAIRN_PAGE_FREELIST) {
            cairn_pager_unref(p, trunk);
            return CAIRN_CORRUPT;
        }
        uint32_t count = cairn_get_u32(t + TRUNK_COUNT_OFF);
        if (count > trunk_capacity(psize)) {
            cairn_pager_unref(p, trunk);
            return CAIRN_CORRUPT;
        }

        uint32_t reused;
        if (count > 0) {
            reused = cairn_get_u32(t + TRUNK_ENTRY_OFF + (size_t)(count - 1) * 4);
            cairn_put_u32(t + TRUNK_COUNT_OFF, count - 1);
            cairn_pager_mark_dirty(p, trunk);
            cairn_pager_unref(p, trunk);
        } else {
            /* The trunk page itself is now free; unlink and reuse it. */
            reused = txn->freelist_head;
            txn->freelist_head = node_next(t);
            cairn_pager_unref(p, trunk);
        }

        if (reused < CAIRN_FIRST_DATA_PAGE || reused >= p->page_count)
            return CAIRN_CORRUPT;

        cairn_page *np;
        rc = cairn_pager_get(p, reused, &np);
        if (rc != CAIRN_OK)
            return rc;
        np->refs = 0;
        memset(np->data, 0, psize);
        cairn_pager_mark_dirty(p, np);
        np->refs = 1;
        if (txn->freelist_count)
            txn->freelist_count--;
        *out = np;
        return CAIRN_OK;
    }

    return cairn_pager_get_new(p, out);
}

cairn_rc cairn_txn_free(cairn_txn *txn, uint32_t pgno) {
    if (pgno < CAIRN_FIRST_DATA_PAGE)
        return CAIRN_OK; /* never reclaim meta pages */

    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;

    if (txn->freelist_head != 0) {
        cairn_page *trunk;
        cairn_rc rc = cairn_pager_get(p, txn->freelist_head, &trunk);
        if (rc != CAIRN_OK)
            return rc;
        uint8_t *t = trunk->data;
        uint32_t count = cairn_get_u32(t + TRUNK_COUNT_OFF);
        if (count < trunk_capacity(psize)) {
            cairn_put_u32(t + TRUNK_ENTRY_OFF + (size_t)count * 4, pgno);
            cairn_put_u32(t + TRUNK_COUNT_OFF, count + 1);
            cairn_pager_mark_dirty(p, trunk);
            cairn_pager_unref(p, trunk);
            {
                cairn_page *fp = NULL;
                if (cairn_pager_get(p, pgno, &fp) == CAIRN_OK) {
                    fp->refs = 0;
                }
            }
            txn->freelist_count++;
            return CAIRN_OK;
        }
        cairn_pager_unref(p, trunk);
        /* current trunk is full: pgno becomes a new trunk below */
    }

    cairn_page *np;
    cairn_rc rc = cairn_pager_get(p, pgno, &np);
    if (rc != CAIRN_OK)
        return rc;
    np->refs = 0;
    node_init(np->data, CAIRN_PAGE_FREELIST, psize);
    node_set_next(np->data, txn->freelist_head);
    cairn_put_u32(np->data + TRUNK_COUNT_OFF, 0);
    cairn_pager_mark_dirty(p, np);
    txn->freelist_head = pgno;
    txn->freelist_count++;
    return CAIRN_OK;
}

cairn_rc cairn_txn_reserve_value(cairn_txn *txn, size_t n) {
    if (n <= txn->value_buf_cap)
        return CAIRN_OK;
    size_t cap = txn->value_buf_cap ? txn->value_buf_cap : 256;
    while (cap < n)
        cap *= 2;
    free(txn->value_buf);
    uint8_t *nb = malloc(cap);
    if (!nb) {
        txn->value_buf = NULL;
        txn->value_buf_cap = 0;
        return CAIRN_NOMEM;
    }
    txn->value_buf = nb;
    txn->value_buf_cap = cap;
    return CAIRN_OK;
}
