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
        size_t take = (uint64_t)plen > remaining ? (size_t)remaining : plen;
        memcpy(dst + off, pg->data + PAGE_HDR_SIZE, take);
        off += take;
        uint32_t next = node_next(pg->data);
        cairn_pager_unref(p, pg);
        remaining -= take;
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
        /* Drop body only if something besides this get still pins the page. */
        cairn_pager_discard_body_min(p, pgno, 2);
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
    /* Small single-page spills: hand back a pointer into the overflow image
     * instead of copying through the txn scratch buffer. */
    if (vl > 0 && vl <= cairn_overflow_capacity(psize) && c->overflow != 0) {
        cairn_page *opg = NULL;
        cairn_rc rc = cairn_pager_get(p, c->overflow, &opg);
        if (rc != CAIRN_OK)
            return rc;
        if (node_type(opg->data) != CAIRN_PAGE_OVERFLOW) {
            cairn_pager_unref(p, opg);
            return CAIRN_CORRUPT;
        }
        out->data = opg->data + PAGE_HDR_SIZE;
        out->size = (size_t)vl;
        /* leave the overflow page pinned for the lifetime of the txn */
        return CAIRN_OK;
    }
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
    if (page->refs > 1)
        cairn_pager_discard_body_min(p, page->pgno, 2);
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

    /* build combined arrays with the new separator at j, right child at j+1 */
    int tc = n + 2;       /* total children */
    int ts = n + 1;       /* total separators */
    for (int i = 0; i <= j; i++)
        childarr[i] = bchild[i];
    childarr[j + 1] = right_child;
    for (int i = j + 1; i < nchild; i++)
        childarr[i + 1] = bchild[i];

    for (int i = 0; i < j; i++)
        separr[i] = bsep[i];
    separr[j].key = sep;
    separr[j].len = sep_len;
    for (int i = j; i < n; i++)
        separr[i + 1] = bsep[i];

    int m = ts / 2; /* promoted separator */

    cairn_page *right;
    rc = cairn_txn_alloc(txn, &right);
    if (rc != CAIRN_OK)
        goto cleanup;

    node_init(d, CAIRN_PAGE_INTERIOR, psize);
    node_set_rightmost(d, childarr[m]);
    for (int i = 0; i < m; i++) {
        rc = node_insert_interior(d, psize, i, separr[i].key, separr[i].len,
                                  childarr[i]);
        if (rc != CAIRN_OK)
            goto cleanup2;
    }
    node_init(right->data, CAIRN_PAGE_INTERIOR, psize);
    node_set_rightmost(right->data, childarr[tc - 1]);
    for (int i = m + 1; i < ts; i++) {
        rc = node_insert_interior(right->data, psize, i - (m + 1),
                                  separr[i].key, separr[i].len, childarr[i]);
        if (rc != CAIRN_OK)
            goto cleanup2;
    }

    out->split = true;
    out->right = right->pgno;
    out->sep_len = separr[m].len;
    out->sep = malloc(separr[m].len ? separr[m].len : 1);
    if (!out->sep) {
        rc = CAIRN_NOMEM;
        goto cleanup2;
    }
    memcpy(out->sep, separr[m].key, separr[m].len);
    cairn_pager_mark_dirty(p, page);
    cairn_pager_mark_dirty(p, right);
    rc = CAIRN_OK;

cleanup2:
    cairn_pager_unref(p, right);
cleanup:
    free(tmp);
    free(childarr);
    free(separr);
    free(bchild);
    free(bsep);
    return rc;
}

static cairn_rc insert_interior_sep(cairn_txn *txn, cairn_page *pg, int j,
                                    const uint8_t *sep, uint32_t sep_len,
                                    uint32_t left_child, uint32_t right_child,
                                    ins_result *out) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    uint8_t *d = pg->data;
    int n = node_ncells(d);
    cairn_rc rc;

    if (j < n) {
        rc = node_insert_interior(d, psize, j, sep, sep_len, left_child);
        if (rc == CAIRN_OK) {
            cairn_pager_mark_dirty(p, pg);
            return node_set_interior_child(d, psize, j + 1, right_child);
        }
    } else {
        rc = node_insert_interior(d, psize, n, sep, sep_len, left_child);
        if (rc == CAIRN_OK) {
            node_set_rightmost(d, right_child);
            cairn_pager_mark_dirty(p, pg);
            return CAIRN_OK;
        }
    }
    if (rc != CAIRN_FULL)
        return rc;
    return split_interior(txn, pg, j, sep, sep_len, left_child, right_child,
                          out);
}

static cairn_rc insert_rec(cairn_txn *txn, uint32_t pgno, const void *key,
                           uint32_t klen, bool inLine, const void *val,
                           uint64_t vlen, uint32_t overflow, bool compressed,
                           uint64_t stored, int flags, ins_result *out) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    out->split = false;
    out->sep = NULL;

    cairn_page *pg;
    cairn_rc rc = cairn_txn_page(txn, pgno, &pg);
    if (rc != CAIRN_OK)
        return rc;
    uint8_t *d = pg->data;

    if (node_type(d) == CAIRN_PAGE_LEAF) {
        int idx;
        bool found;
        rc = node_search(d, psize, key, klen, &idx, &found);
        if (rc != CAIRN_OK) {
            cairn_pager_unref(p, pg);
            return rc;
        }
        uint32_t old_ovf = 0;
        uint64_t old_vl = 0;
        bool had_ovf = false;
        if (found) {
            if (flags & CAIRN_NOOVERWRITE) {
                cairn_pager_unref(p, pg);
                return CAIRN_EXISTS;
            }
            leaf_cell c;
            rc = node_get_leaf(d, psize, idx, &c);
            if (rc != CAIRN_OK) {
                cairn_pager_unref(p, pg);
                return rc;
            }
            if (!(c.flags & CELL_FLAG_INLINE)) {
                had_ovf = true;
                old_ovf = c.overflow;
                old_vl = c.stored_len;
            }
            node_delete(d, psize, idx);
        }

        lentry e = {key, klen, vlen, inLine, val, overflow, compressed, stored};
        rc = node_insert_leaf(d, psize, idx, key, klen, val, vlen, inLine,
                              overflow, compressed, stored);
        if (rc == CAIRN_FULL)
            rc = split_leaf(txn, pg, idx, &e, out);
        else
            cairn_pager_mark_dirty(p, pg);

        if (rc == CAIRN_OK && had_ovf)
            cairn_overflow_free(txn, old_ovf, old_vl);
        cairn_pager_unref(p, pg);
        return rc;
    }

    /* interior */
    int idx;
    bool found;
    rc = node_search(d, psize, key, klen, &idx, &found);
    if (rc != CAIRN_OK) {
        cairn_pager_unref(p, pg);
        return rc;
    }
    int child_idx = found ? idx + 1 : idx;
    uint32_t child;
    rc = interior_child(d, psize, child_idx, &child);
    if (rc != CAIRN_OK) {
        cairn_pager_unref(p, pg);
        return rc;
    }
    if (child < CAIRN_FIRST_DATA_PAGE || child >= p->page_count) {
        cairn_pager_unref(p, pg);
        return CAIRN_CORRUPT;
    }

    ins_result sub;
    rc = insert_rec(txn, child, key, klen, inLine, val, vlen, overflow,
                    compressed, stored, flags, &sub);
    if (rc != CAIRN_OK) {
        cairn_pager_unref(p, pg);
        return rc;
    }
    if (!sub.split) {
        cairn_pager_unref(p, pg);
        return CAIRN_OK;
    }

    rc = insert_interior_sep(txn, pg, child_idx, sub.sep, sub.sep_len, child,
                             sub.right, out);
    free(sub.sep);
    cairn_pager_unref(p, pg);
    return rc;
}

cairn_rc cairn_btree_put(cairn_txn *txn, uint32_t *rootp, const void *key,
                         uint32_t key_len, const void *val, uint64_t val_len,
                         int flags) {
    if (txn->read_only)
        return CAIRN_READONLY;
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    if (key_len == 0 || key_len > psize / 4)
        return CAIRN_INVAL;

    bool inLine = val_len <= cairn_inline_max(psize);
    uint32_t overflow = 0;
    bool compressed = false;
    uint64_t stored = val_len;
    if (!inLine) {
        const void *chain = val;
        uint64_t chain_len = val_len;
        uint8_t *comp = NULL;
        size_t clen = 0;
        if (cairn_lz_compress(val, val_len, &comp, &clen) == CAIRN_OK &&
            clen < val_len) {
            compressed = true;
            chain = comp;
            chain_len = clen;
            stored = clen;
        }
        cairn_rc rc = cairn_overflow_write(txn, chain, chain_len, &overflow);
        free(comp);
        if (rc != CAIRN_OK)
            return rc;
    }

    if (*rootp == 0) {
        cairn_page *pg;
        cairn_rc rc = cairn_txn_alloc(txn, &pg);
        if (rc != CAIRN_OK) {
            if (!inLine)
                cairn_overflow_free(txn, overflow, stored);
            return rc;
        }
        node_init(pg->data, CAIRN_PAGE_LEAF, psize);
        rc = node_insert_leaf(pg->data, psize, 0, key, key_len, val, val_len,
                              inLine, overflow, compressed, stored);
        cairn_pager_mark_dirty(p, pg);
        *rootp = pg->pgno;
        cairn_pager_unref(p, pg);
        return rc;
    }

    ins_result out = {0};
    cairn_rc rc = insert_rec(txn, *rootp, key, key_len, inLine, val, val_len,
                             overflow, compressed, stored, flags, &out);
    if (rc != CAIRN_OK) {
        free(out.sep);
        if (!inLine && rc == CAIRN_EXISTS)
            cairn_overflow_free(txn, overflow, stored);
        return rc;
    }
    if (out.split) {
        cairn_page *nr;
        rc = cairn_txn_alloc(txn, &nr);
        if (rc != CAIRN_OK) {
            free(out.sep);
            return rc;
        }
        node_init(nr->data, CAIRN_PAGE_INTERIOR, psize);
        node_set_rightmost(nr->data, out.right);
        rc = node_insert_interior(nr->data, psize, 0, out.sep, out.sep_len,
                                  *rootp);
        cairn_pager_mark_dirty(p, nr);
        *rootp = nr->pgno;
        cairn_pager_unref(p, nr);
        free(out.sep);
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* deletion (prunes fully-emptied nodes and collapses the root)       */
/* ------------------------------------------------------------------ */

/* A node is "drained" when it can no longer route to any entry: a leaf with no
 * cells, or an interior node with no separators and no rightmost child. */
static bool node_drained(const uint8_t *d) {
    if (node_is_leaf(d))
        return node_ncells(d) == 0;
    return node_ncells(d) == 0 && node_rightmost(d) == 0;
}

static cairn_rc del_rec(cairn_txn *txn, uint32_t pgno, const void *key,
                        uint32_t klen, bool *drained) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    *drained = false;

    cairn_page *pg;
    cairn_rc rc = cairn_txn_page(txn, pgno, &pg);
    if (rc != CAIRN_OK)
        return rc;
    uint8_t *d = pg->data;

    if (node_type(d) == CAIRN_PAGE_LEAF) {
        int idx;
        bool found;
        rc = node_search(d, psize, key, klen, &idx, &found);
        if (rc != CAIRN_OK || !found) {
            cairn_pager_unref(p, pg);
            return rc == CAIRN_OK ? CAIRN_NOTFOUND : rc;
        }
        leaf_cell c;
        rc = node_get_leaf(d, psize, idx, &c);
        if (rc != CAIRN_OK) {
            cairn_pager_unref(p, pg);
            return rc;
        }
        uint32_t ov = 0;
        uint64_t vl = 0;
        bool had_ovf = !(c.flags & CELL_FLAG_INLINE);
        if (had_ovf) {
            ov = c.overflow;
            vl = c.stored_len;
        }
        node_delete(d, psize, idx);
        cairn_pager_mark_dirty(p, pg);
        *drained = node_drained(d);
        cairn_pager_unref(p, pg);
        if (had_ovf)
            cairn_overflow_free(txn, ov, vl);
        return CAIRN_OK;
    }

    if (node_type(d) != CAIRN_PAGE_INTERIOR) {
        cairn_pager_unref(p, pg);
        return CAIRN_CORRUPT;
    }

    int idx;
    bool found;
    rc = node_search(d, psize, key, klen, &idx, &found);
    if (rc != CAIRN_OK) {
        cairn_pager_unref(p, pg);
        return rc;
    }
    int child_idx = found ? idx + 1 : idx;
    uint32_t child;
    rc = interior_child(d, psize, child_idx, &child);
    if (rc != CAIRN_OK) {
        cairn_pager_unref(p, pg);
        return rc;
    }
    if (child < CAIRN_FIRST_DATA_PAGE || child >= p->page_count) {
        cairn_pager_unref(p, pg);
        return CAIRN_CORRUPT;
    }

    bool child_drained;
    rc = del_rec(txn, child, key, klen, &child_drained);
    if (rc != CAIRN_OK) {
        cairn_pager_unref(p, pg);
        return rc;
    }

    if (child_drained) {
        int n = node_ncells(d);
        if (child_idx < n) {
            /* cell[child_idx] holds the drained child as its left child */
            node_delete(d, psize, child_idx);
        } else if (n > 0) {
            /* the drained child is the rightmost; promote the previous one */
            interior_cell prev;
            rc = node_get_interior(d, psize, n - 1, &prev);
            if (rc != CAIRN_OK) {
                cairn_pager_unref(p, pg);
                return rc;
            }
            node_delete(d, psize, n - 1);
            node_set_rightmost(d, prev.child);
        } else {
            /* the only child is gone */
            node_set_rightmost(d, 0);
        }
        cairn_pager_mark_dirty(p, pg);
        cairn_txn_free(txn, child);
    }

    *drained = node_drained(d);
    cairn_pager_unref(p, pg);
    return CAIRN_OK;
}

cairn_rc cairn_btree_del(cairn_txn *txn, uint32_t *rootp, const void *key,
                         uint32_t key_len) {
    if (txn->read_only)
        return CAIRN_READONLY;
    cairn_pager *p = &txn->db->pager;
    if (*rootp == 0)
        return CAIRN_NOTFOUND;

    bool drained;
    cairn_rc rc = del_rec(txn, *rootp, key, key_len, &drained);
    if (rc != CAIRN_OK)
        return rc;

    if (drained) {
        cairn_txn_free(txn, *rootp);
        *rootp = 0;
        return CAIRN_OK;
    }

    /* collapse chains of single-child interior roots */
    for (;;) {
        cairn_page *pg;
        if (cairn_txn_page(txn, *rootp, &pg) != CAIRN_OK)
            break;
        if (node_type(pg->data) == CAIRN_PAGE_INTERIOR &&
            node_ncells(pg->data) == 0) {
            uint32_t only = node_rightmost(pg->data);
            cairn_pager_unref(p, pg);
            if (only < CAIRN_FIRST_DATA_PAGE || only >= p->page_count)
                break;
            uint32_t old = *rootp;
            *rootp = only;
            cairn_txn_free(txn, old);
        } else {
            cairn_pager_unref(p, pg);
            break;
        }
    }
    return CAIRN_OK;
}
