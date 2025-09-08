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
