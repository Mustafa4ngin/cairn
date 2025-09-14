/*
 * Node layer: parsing and editing of leaf and interior B+-tree pages. Every
 * read here defends against a malformed page image, because the same code runs
 * over pages that came straight off disk (and, for the fuzzers, straight from
 * untrusted input). The edit helpers, by contrast, only ever run on pages this
 * library itself built up during a write transaction.
 */
#include "cairn_internal.h"

#include <stdlib.h>
#include <string.h>

int cairn_key_cmp(const void *a, uint32_t alen, const void *b, uint32_t blen) {
    uint32_t n = alen < blen ? alen : blen;
    int c = n ? memcmp(a, b, n) : 0;
    if (c != 0)
        return c;
    if (alen < blen)
        return -1;
    if (alen > blen)
        return 1;
    return 0;
}

void node_init(uint8_t *pg, uint8_t type, uint32_t page_size) {
    memset(pg, 0, page_size);
    node_set_type(pg, type);
    node_set_ncells(pg, 0);
    node_set_cell_top(pg, (uint16_t)page_size);
    node_set_frag(pg, 0);
    node_set_next(pg, 0);
    if (type == CAIRN_PAGE_INTERIOR)
        node_set_rightmost(pg, 0);
}

static size_t contiguous_gap(const uint8_t *pg) {
    size_t ptr_end = node_ptr_array_off(pg) + (size_t)node_ncells(pg) * 2;
    size_t top = node_cell_top(pg);
    return top > ptr_end ? top - ptr_end : 0;
}

size_t node_free_space(const uint8_t *pg, uint32_t page_size) {
    (void)page_size;
    return contiguous_gap(pg) + node_frag(pg);
}

/* ------------------------------------------------------------------ */
/* parsing                                                            */
/* ------------------------------------------------------------------ */

cairn_rc node_get_leaf(const uint8_t *pg, uint32_t page_size, int i,
                       leaf_cell *out) {
    int n = node_ncells(pg);
    if (i < 0 || i >= n)
        return CAIRN_CORRUPT;
    if (node_ptr_array_off(pg) + (size_t)(i + 1) * 2 > page_size)
        return CAIRN_CORRUPT;

    uint16_t off = node_cell_ptr(pg, i);
    if (off < PAGE_HDR_SIZE || off >= page_size)
        return CAIRN_CORRUPT;

    const uint8_t *p = pg + off;
    const uint8_t *end = pg + page_size;

    uint64_t kl, vl;
    int k = cairn_varint_decode(p, end, &kl);
    if (k == 0)
        return CAIRN_CORRUPT;
    p += k;
    int v = cairn_varint_decode(p, end, &vl);
    if (v == 0)
        return CAIRN_CORRUPT;
    p += v;
    if (p >= end)
        return CAIRN_CORRUPT;
    uint8_t flags = *p++;

    out->compressed = (flags & CELL_FLAG_COMPRESSED) != 0;
    out->stored_len = vl;
    if (out->compressed) {
        uint64_t sl;
        int s = cairn_varint_decode(p, end, &sl);
        if (s == 0)
            return CAIRN_CORRUPT;
        p += s;
        out->stored_len = sl;
    }

    if (kl > page_size)
        return CAIRN_CORRUPT;
    if ((uint64_t)(end - p) < kl)
        return CAIRN_CORRUPT;

    out->key = p;
    out->key_len = (uint32_t)kl;
    out->val_len = vl;
    out->flags = flags;
    p += kl;

    if (flags & CELL_FLAG_INLINE) {
        if ((uint64_t)(end - p) + 1 < vl)
            return CAIRN_CORRUPT;
        out->inline_val = p;
        out->overflow = 0;
    } else {
        if ((uint64_t)(end - p) < 4)
            return CAIRN_CORRUPT;
        out->inline_val = NULL;
        out->overflow = cairn_get_u32(p);
    }
    return CAIRN_OK;
}

cairn_rc node_get_interior(const uint8_t *pg, uint32_t page_size, int i,
                           interior_cell *out) {
    int n = node_ncells(pg);
    if (i < 0 || i >= n)
        return CAIRN_CORRUPT;
    if (node_ptr_array_off(pg) + (size_t)(i + 1) * 2 > page_size)
        return CAIRN_CORRUPT;

    uint16_t off = node_cell_ptr(pg, i);
    if (off < PAGE_HDR_SIZE || off >= page_size)
        return CAIRN_CORRUPT;

    const uint8_t *p = pg + off;
    const uint8_t *end = pg + page_size;

    uint64_t kl;
    int k = cairn_varint_decode(p, end, &kl);
    if (k == 0)
        return CAIRN_CORRUPT;
    p += k;
    if ((uint64_t)(end - p) < 4)
        return CAIRN_CORRUPT;
    uint32_t child = cairn_get_u32(p);
    p += 4;

    if (kl > page_size)
        return CAIRN_CORRUPT;
    if ((uint64_t)(end - p) < kl)
        return CAIRN_CORRUPT;

    out->key = p;
    out->key_len = (uint32_t)kl;
    out->child = child;
    return CAIRN_OK;
}

/* ------------------------------------------------------------------ */
/* sizing                                                             */
/* ------------------------------------------------------------------ */

size_t node_leaf_cell_size(uint32_t key_len, uint64_t val_len, bool inLine,
                           bool compressed, uint64_t stored_len) {
    size_t s = (size_t)cairn_varint_len(key_len) +
               (size_t)cairn_varint_len(val_len) + 1u + key_len;
    if (compressed)
        s += (size_t)cairn_varint_len(stored_len);
    s += inLine ? (size_t)val_len : 4u;
    return s;
}

size_t node_interior_cell_size(uint32_t key_len) {
    return (size_t)cairn_varint_len(key_len) + 4u + key_len;
}

static size_t cell_size_at(const uint8_t *pg, uint32_t page_size, int i) {
    if (node_is_leaf(pg)) {
        leaf_cell c;
        if (node_get_leaf(pg, page_size, i, &c) != CAIRN_OK)
            return 0;
        return node_leaf_cell_size(c.key_len, c.val_len,
                                   (c.flags & CELL_FLAG_INLINE) != 0,
                                   c.compressed, c.stored_len);
    } else {
        interior_cell c;
        if (node_get_interior(pg, page_size, i, &c) != CAIRN_OK)
            return 0;
        return node_interior_cell_size(c.key_len);
    }
}

/* ------------------------------------------------------------------ */
/* compaction & editing                                               */
/* ------------------------------------------------------------------ */

static cairn_rc node_compact(uint8_t *pg, uint32_t page_size) {
    uint8_t *tmp = malloc(page_size);
    if (!tmp)
        return CAIRN_NOMEM;

    int n = node_ncells(pg);
    size_t hdr = node_ptr_array_off(pg) + (size_t)n * 2;
    memcpy(tmp, pg, hdr);

    size_t top = page_size;
    for (int i = 0; i < n; i++) {
        size_t csz = cell_size_at(pg, page_size, i);
        uint16_t off = node_cell_ptr(pg, i);
        top -= csz;
        memcpy(tmp + top, pg + off, csz);
        cairn_put_u16(tmp + node_ptr_array_off(pg) + (size_t)i * 2,
                      (uint16_t)top);
    }
    node_set_cell_top(tmp, (uint16_t)top);
    node_set_frag(tmp, 0);
    memcpy(pg, tmp, page_size);
    free(tmp);
    return CAIRN_OK;
}

/* Reserve `csz` content bytes plus a pointer slot, compacting if needed.
 * On success returns the offset where the caller should write the cell. */
static cairn_rc reserve_cell(uint8_t *pg, uint32_t page_size, size_t csz,
                             uint16_t *out_off) {
    size_t need = csz + 2; /* pointer slot too */
    if (contiguous_gap(pg) < need) {
        if (node_free_space(pg, page_size) < need)
            return CAIRN_FULL;
        cairn_rc rc = node_compact(pg, page_size);
        if (rc != CAIRN_OK)
            return rc;
        if (contiguous_gap(pg) < need)
            return CAIRN_FULL;
    }
    uint16_t top = node_cell_top(pg);
    top = (uint16_t)(top - csz);
    node_set_cell_top(pg, top);
    *out_off = top;
    return CAIRN_OK;
}

cairn_rc node_insert_leaf(uint8_t *pg, uint32_t page_size, int index,
                          const void *key, uint32_t key_len, const void *val,
                          uint64_t val_len, bool inLine, uint32_t overflow,
                          bool compressed, uint64_t stored_len) {
    size_t csz =
        node_leaf_cell_size(key_len, val_len, inLine, compressed, stored_len);
    uint16_t off;
    cairn_rc rc = reserve_cell(pg, page_size, csz, &off);
    if (rc != CAIRN_OK)
        return rc;

    uint8_t *p = pg + off;
    uint8_t *cend = pg + page_size;
    p += cairn_varint_encode(p, cend, key_len);
    p += cairn_varint_encode(p, cend, val_len);
    uint8_t flags = 0;
    if (inLine)
        flags |= CELL_FLAG_INLINE;
    if (compressed)
        flags |= CELL_FLAG_COMPRESSED;
    *p++ = flags;
    if (compressed)
        p += cairn_varint_encode(p, cend, stored_len);
    memcpy(p, key, key_len);
    p += key_len;
    if (inLine) {
        if (val_len)
            memcpy(p, val, (size_t)val_len);
    } else {
        cairn_put_u32(p, overflow);
    }

    int n = node_ncells(pg);
    uint8_t *arr = pg + node_ptr_array_off(pg);
    memmove(arr + (size_t)(index + 1) * 2, arr + (size_t)index * 2,
            (size_t)(n - index) * 2);
    cairn_put_u16(arr + (size_t)index * 2, off);
    node_set_ncells(pg, (uint16_t)(n + 1));
    return CAIRN_OK;
}

cairn_rc node_insert_interior(uint8_t *pg, uint32_t page_size, int index,
                              const void *key, uint32_t key_len,
                              uint32_t child) {
    size_t csz = node_interior_cell_size(key_len);
    uint16_t off;
    cairn_rc rc = reserve_cell(pg, page_size, csz, &off);
    if (rc != CAIRN_OK)
        return rc;

    uint8_t *p = pg + off;
    uint8_t *cend = pg + page_size;
    p += cairn_varint_encode(p, cend, key_len);
    cairn_put_u32(p, child);
    p += 4;
    memcpy(p, key, key_len);

    int n = node_ncells(pg);
    uint8_t *arr = pg + node_ptr_array_off(pg);
    memmove(arr + (size_t)(index + 1) * 2, arr + (size_t)index * 2,
            (size_t)(n - index) * 2);
    cairn_put_u16(arr + (size_t)index * 2, off);
    node_set_ncells(pg, (uint16_t)(n + 1));
    return CAIRN_OK;
}

void node_delete(uint8_t *pg, uint32_t page_size, int index) {
    int n = node_ncells(pg);
    if (index < 0 || index >= n)
        return;

    size_t csz = cell_size_at(pg, page_size, index);
    uint16_t off = node_cell_ptr(pg, index);

    if (off == node_cell_top(pg))
        node_set_cell_top(pg, (uint16_t)(off + csz)); /* reclaim contiguous */
    else
        node_set_frag(pg, (uint16_t)(node_frag(pg) + csz));

    uint8_t *arr = pg + node_ptr_array_off(pg);
    memmove(arr + (size_t)index * 2, arr + (size_t)(index + 1) * 2,
            (size_t)(n - index - 1) * 2);
    node_set_ncells(pg, (uint16_t)(n - 1));
}

cairn_rc node_set_interior_child(uint8_t *pg, uint32_t page_size, int i,
                                 uint32_t child) {
    int n = node_ncells(pg);
    if (i < 0 || i >= n)
        return CAIRN_CORRUPT;
    if (node_ptr_array_off(pg) + (size_t)(i + 1) * 2 > page_size)
        return CAIRN_CORRUPT;
    uint16_t off = node_cell_ptr(pg, i);
    if (off < PAGE_HDR_SIZE || off >= page_size)
        return CAIRN_CORRUPT;
    uint8_t *p = pg + off;
    const uint8_t *end = pg + page_size;
    uint64_t kl;
    int k = cairn_varint_decode(p, end, &kl);
    if (k == 0)
        return CAIRN_CORRUPT;
    p += k;
    if ((uint64_t)(end - p) < 4)
        return CAIRN_CORRUPT;
    cairn_put_u32(p, child);
    return CAIRN_OK;
}

cairn_rc node_search(const uint8_t *pg, uint32_t page_size, const void *key,
                     uint32_t key_len, int *index, bool *found) {
    int lo = 0, hi = node_ncells(pg);
    int leaf = node_is_leaf(pg);
    *found = false;

    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        const uint8_t *ck;
        uint32_t cklen;
        if (leaf) {
            leaf_cell c;
            cairn_rc rc = node_get_leaf(pg, page_size, mid, &c);
            if (rc != CAIRN_OK)
                return rc;
            ck = c.key;
            cklen = c.key_len;
        } else {
            interior_cell c;
            cairn_rc rc = node_get_interior(pg, page_size, mid, &c);
            if (rc != CAIRN_OK)
                return rc;
            ck = c.key;
            cklen = c.key_len;
        }
        int cmp = cairn_key_cmp(key, key_len, ck, cklen);
        if (cmp == 0) {
            *index = mid;
            *found = true;
            return CAIRN_OK;
        }
        if (cmp < 0)
            hi = mid;
        else
            lo = mid + 1;
    }
    *index = lo;
    return CAIRN_OK;
}
