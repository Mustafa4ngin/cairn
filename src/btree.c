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

cairn_rc cairn_btree_get(cairn_txn *txn, uint32_t root, const void *key,
                         uint32_t key_len, cairn_val *out) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    if (root == 0)
        return CAIRN_NOTFOUND;

    uint32_t pgno = root;
    for (int depth = 0; depth < MAX_DESCENT; depth++) {
        cairn_page *pg;
        cairn_rc rc = cairn_txn_page(txn, pgno, &pg);
        if (rc != CAIRN_OK)
            return rc;
        uint8_t *d = pg->data;
        uint8_t type = node_type(d);

        if (type == CAIRN_PAGE_LEAF) {
            int idx;
            bool found;
            rc = node_search(d, psize, key, key_len, &idx, &found);
            if (rc != CAIRN_OK) {
                cairn_pager_unref(p, pg);
                return rc;
            }
            if (!found) {
                cairn_pager_unref(p, pg);
                return CAIRN_NOTFOUND;
            }
            leaf_cell c;
            rc = node_get_leaf(d, psize, idx, &c);
            if (rc != CAIRN_OK) {
                cairn_pager_unref(p, pg);
                return rc;
            }
            rc = cairn_value_materialize(txn, &c, out);
            cairn_pager_unref(p, pg);
            return rc;
        } else if (type == CAIRN_PAGE_INTERIOR) {
            int idx;
            bool found;
            rc = node_search(d, psize, key, key_len, &idx, &found);
            if (rc != CAIRN_OK) {
                cairn_pager_unref(p, pg);
                return rc;
            }
            int child_idx = found ? idx + 1 : idx;
            uint32_t child;
            rc = interior_child(d, psize, child_idx, &child);
            cairn_pager_unref(p, pg);
            if (rc != CAIRN_OK)
                return rc;
            if (child < CAIRN_FIRST_DATA_PAGE || child >= p->page_count)
                return CAIRN_CORRUPT;
            pgno = child;
        } else {
            cairn_pager_unref(p, pg);
            return CAIRN_CORRUPT;
        }
    }
    return CAIRN_CORRUPT;
}

/* ------------------------------------------------------------------ */
/* insertion                                                          */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *key;
    uint32_t klen;
    uint64_t vlen;
    bool inl;
    const uint8_t *ival;
    uint32_t ovf;
    bool compressed;
    uint64_t stored;
} lentry;

static cairn_rc put_lentry(uint8_t *pg, uint32_t psize, int at,
                           const lentry *e) {
    return node_insert_leaf(pg, psize, at, e->key, e->klen, e->ival, e->vlen,
                            e->inl, e->ovf, e->compressed, e->stored);
}

static cairn_rc split_leaf(cairn_txn *txn, cairn_page *page, int idx,
                           const lentry *newe, ins_result *out) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    uint8_t *d = page->data;
    int n = node_ncells(d);
    int total = n + 1;

    uint8_t *tmp = malloc(psize);
    lentry *es = malloc((size_t)total * sizeof(lentry));
    if (!tmp || !es) {
        free(tmp);
        free(es);
        return CAIRN_NOMEM;
    }
    memcpy(tmp, d, psize);

    int w = 0;
    for (int i = 0; i < n; i++) {
        if (i == idx)
            es[w++] = *newe;
        leaf_cell c;
        cairn_rc rc = node_get_leaf(tmp, psize, i, &c);
        if (rc != CAIRN_OK) {
            free(tmp);
            free(es);
            return rc;
        }
        es[w].key = c.key;
        es[w].klen = c.key_len;
        es[w].vlen = c.val_len;
        es[w].inl = (c.flags & CELL_FLAG_INLINE) != 0;
        es[w].ival = c.inline_val;
        es[w].ovf = c.overflow;
        es[w].compressed = c.compressed;
        es[w].stored = c.stored_len;
        w++;
    }
    if (idx >= n)
        es[w++] = *newe;

    int half = total / 2;

    cairn_page *right;
    cairn_rc rc = cairn_txn_alloc(txn, &right);
    if (rc != CAIRN_OK) {
        free(tmp);
        free(es);
        return rc;
    }

    node_init(d, CAIRN_PAGE_LEAF, psize);
    for (int i = 0; i < half; i++) {
        rc = put_lentry(d, psize, i, &es[i]);
        if (rc != CAIRN_OK)
            goto done;
    }
    node_init(right->data, CAIRN_PAGE_LEAF, psize);
    for (int i = half; i < total; i++) {
        rc = put_lentry(right->data, psize, i - half, &es[i]);
        if (rc != CAIRN_OK)
            goto done;
    }

    out->split = true;
    out->right = right->pgno;
    out->sep_len = es[half].klen;
    out->sep = malloc(es[half].klen ? es[half].klen : 1);
    if (!out->sep) {
        rc = CAIRN_NOMEM;
        goto done;
    }
    memcpy(out->sep, es[half].key, es[half].klen);
    cairn_pager_mark_dirty(p, page);
    cairn_pager_mark_dirty(p, right);
    rc = CAIRN_OK;

done:
    cairn_pager_unref(p, right);
    free(tmp);
    free(es);
    return rc;
}

typedef struct {
    const uint8_t *key;
    uint32_t len;
} sepref;

static cairn_rc split_interior(cairn_txn *txn, cairn_page *page, int j,
                               const uint8_t *sep, uint32_t sep_len,
                               uint32_t left_child, uint32_t right_child,
                               ins_result *out) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    uint8_t *d = page->data;
    int n = node_ncells(d);

    uint8_t *tmp = malloc(psize);
    uint32_t *childarr = malloc((size_t)(n + 2) * sizeof(uint32_t));
    sepref *separr = malloc((size_t)(n + 1) * sizeof(sepref));
    if (!tmp || !childarr || !separr) {
        free(tmp);
        free(childarr);
        free(separr);
        return CAIRN_NOMEM;
    }
    memcpy(tmp, d, psize);

    /* base children/separators from the existing node */
    int nchild = n + 1;
    uint32_t *bchild = malloc((size_t)nchild * sizeof(uint32_t));
    sepref *bsep = malloc((size_t)n * sizeof(sepref));
    cairn_rc rc = CAIRN_OK;
    if (!bchild || !bsep) {
        rc = CAIRN_NOMEM;
        goto cleanup;
    }
    for (int i = 0; i < n; i++) {
        interior_cell c;
        rc = node_get_interior(tmp, psize, i, &c);
        if (rc != CAIRN_OK)
            goto cleanup;
        bchild[i] = c.child;
        bsep[i].key = c.key;
        bsep[i].len = c.key_len;
    }
    bchild[n] = node_rightmost(tmp);
    bchild[j] = left_child; /* ensure left side is the descended child */
