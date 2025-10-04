/*
 * The B+-tree itself: point lookup, insertion with node splits, deletion, and
 * the overflow-page chains that back values too large to store inline.
 *
 * The tree is modified in place within a write transaction; splits propagate
 * upward and a root split grows the tree by one level. Interior nodes hold N
 * separator keys with N left children (one per cell) plus a rightmost child;
 * descent for key K follows the child to the left of the first separator > K,
 * or the rightmost child when K is past every separator.
 */
#include "cairn_internal.h"

#include "cairn_lz.h"

#include <stdlib.h>
#include <string.h>

#define MAX_DESCENT 64

/* Result of an insert that may have split a node and needs the parent to
 * absorb a new separator/right-child pair. */
typedef struct ins_result {
    bool split;
    uint32_t right;     /* new right sibling page number */
    uint8_t *sep;       /* malloc'd separator key promoted to the parent */
    uint32_t sep_len;
} ins_result;

/* ------------------------------------------------------------------ */
/* overflow chains                                                    */
/* ------------------------------------------------------------------ */

cairn_rc cairn_overflow_write(cairn_txn *txn, const void *data, uint64_t len,
                              uint32_t *first_out) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    size_t cap = cairn_overflow_capacity(psize);
    const uint8_t *src = data;
    uint64_t remaining = len;
    uint32_t first = 0;
    cairn_page *prev = NULL;

    while (remaining > 0) {
        cairn_page *pg;
        cairn_rc rc = cairn_txn_alloc(txn, &pg);
        if (rc != CAIRN_OK) {
            if (prev)
                cairn_pager_unref(p, prev);
            return rc;
        }
        node_set_type(pg->data, CAIRN_PAGE_OVERFLOW);
        node_set_next(pg->data, 0);

        size_t chunk = remaining < cap ? (size_t)remaining : cap;
        cairn_put_u16(pg->data + OVF_OFF_PAYLOAD_LEN, (uint16_t)chunk);
        memcpy(pg->data + PAGE_HDR_SIZE, src, chunk);
        src += chunk;
        remaining -= chunk;
        cairn_pager_mark_dirty(p, pg);

        if (first == 0)
            first = pg->pgno;
        if (prev) {
            node_set_next(prev->data, pg->pgno);
            cairn_pager_mark_dirty(p, prev);
            cairn_pager_unref(p, prev);
        }
        prev = pg;
    }
    if (prev)
        cairn_pager_unref(p, prev);
    *first_out = first;
    return CAIRN_OK;
}

cairn_rc cairn_overflow_read(cairn_txn *txn, uint32_t first, uint64_t len,
                             uint8_t *dst) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    size_t cap = cairn_overflow_capacity(psize);
    uint64_t remaining = len;
    uint32_t pgno = first;
    uint64_t off = 0;

    while (remaining > 0) {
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
        /* number of payload bytes this page declares it holds */
        size_t plen = cairn_get_u16(pg->data + OVF_OFF_PAYLOAD_LEN);
        if (plen > cap) { /* cannot exceed the page's payload area */
            cairn_pager_unref(p, pg);
            return CAIRN_CORRUPT;
        }
        memcpy(dst + off, pg->data + PAGE_HDR_SIZE, plen);
        off += plen;
        uint32_t next = node_next(pg->data);
        cairn_pager_unref(p, pg);
        if (plen >= remaining)
            remaining = 0;
        else
            remaining -= plen;
        if (remaining > 0 && next == 0)
            return CAIRN_CORRUPT;
        pgno = next;
    }
    return CAIRN_OK;
}

cairn_rc cairn_overflow_free(cairn_txn *txn, uint32_t first, uint64_t len) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    size_t cap = cairn_overflow_capacity(psize);
    uint64_t pages = (len + cap - 1) / cap;
    uint32_t pgno = first;

    for (uint64_t i = 0; i < pages; i++) {
        if (pgno < CAIRN_FIRST_DATA_PAGE || pgno >= p->page_count)
            break;
        cairn_page *pg;
        if (cairn_pager_get(p, pgno, &pg) != CAIRN_OK)
            break;
        uint32_t next = node_next(pg->data);
        cairn_pager_unref(p, pg);
        cairn_txn_free(txn, pgno);
        pgno = next;
    }
    return CAIRN_OK;
}

/* ------------------------------------------------------------------ */
/* value materialization                                              */
/* ------------------------------------------------------------------ */

cairn_rc cairn_value_materialize(cairn_txn *txn, const leaf_cell *c,
                                 cairn_val *out) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    uint64_t vl = c->val_len;
    uint64_t maxchain = (uint64_t)p->page_count * cairn_overflow_capacity(psize);

    if (c->flags & CELL_FLAG_INLINE) {
        cairn_rc rc = cairn_txn_reserve_value(txn, vl ? (size_t)vl : 1);
        if (rc != CAIRN_OK)
            return rc;
        memcpy(txn->value_buf, c->inline_val, (size_t)vl);
        out->data = txn->value_buf;
        out->size = (size_t)vl;
        return CAIRN_OK;
    }

    if (c->compressed) {
        uint64_t sl = c->stored_len;
        if (sl > maxchain || vl > CAIRN_LZ_MAX_OUTPUT)
            return CAIRN_CORRUPT;
        uint8_t *cbuf = malloc(sl ? (size_t)sl : 1);
        if (!cbuf)
            return CAIRN_NOMEM;
        cairn_rc rc = cairn_overflow_read(txn, c->overflow, sl, cbuf);
        if (rc == CAIRN_OK)
            rc = cairn_txn_reserve_value(txn, vl ? (size_t)vl : 1);
        if (rc == CAIRN_OK)
            rc = cairn_lz_decompress_into(txn->value_buf, (size_t)vl, cbuf,
                                          (size_t)sl);
        free(cbuf);
        if (rc != CAIRN_OK)
            return rc;
        out->data = txn->value_buf;
        out->size = (size_t)vl;
        return CAIRN_OK;
    }

    if (vl > maxchain)
        return CAIRN_CORRUPT;
    cairn_rc rc = cairn_txn_reserve_value(txn, vl ? (size_t)vl : 1);
    if (rc != CAIRN_OK)
        return rc;
    rc = cairn_overflow_read(txn, c->overflow, vl, txn->value_buf);
    if (rc != CAIRN_OK)
        return rc;
    out->data = txn->value_buf;
    out->size = (size_t)vl;
    return CAIRN_OK;
}

/* ------------------------------------------------------------------ */
/* lookup                                                             */
/* ------------------------------------------------------------------ */

static cairn_rc interior_child(const uint8_t *d, uint32_t psize, int child_idx,
                               uint32_t *child) {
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
    return CAIRN_OK;
}
