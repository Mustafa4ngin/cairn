/*
 * Named sub-databases. Each named database is its own B+-tree; the mapping from
 * name to tree root lives in a separate catalog tree whose root is recorded in
 * the meta page (catalog_root). A handle caches the sub-tree root for the life
 * of a transaction and flushes any change back to the catalog on close.
 *
 * Catalog value layout (a "subdb descriptor", 16 bytes):
 *   [0..2)  magic "SD"
 *   [2]     version (1)
 *   [3]     flags
 *   [4..8)  root page number
 *   [8..16) entry count
 */
#include "cairn_internal.h"

#include <stdlib.h>
#include <string.h>

#define SUBDB_DESC_SIZE 16
#define SUBDB_VERSION 1
static const uint8_t SUBDB_MAGIC[2] = {'S', 'D'};

struct cairn_dbi {
    cairn_txn *txn;
    char *name;
    uint32_t name_len;
    uint32_t root;
    uint64_t entries;
    bool dirty;
};

static void build_desc(uint8_t *d, uint32_t root, uint64_t entries) {
    memcpy(d, SUBDB_MAGIC, 2);
    d[2] = SUBDB_VERSION;
    d[3] = 0;
    cairn_put_u32(d + 4, root);
    cairn_put_u64(d + 8, entries);
}

static cairn_rc parse_desc(const uint8_t *d, size_t n, uint64_t page_count,
                           uint32_t *root, uint64_t *entries) {
    if (n != SUBDB_DESC_SIZE)
        return CAIRN_CORRUPT;
    if (memcmp(d, SUBDB_MAGIC, 2) != 0 || d[2] != SUBDB_VERSION)
        return CAIRN_CORRUPT;
    uint32_t r = cairn_get_u32(d + 4);
    if (r >= page_count)
        return CAIRN_CORRUPT;
    *root = r;
    *entries = cairn_get_u64(d + 8);
    return CAIRN_OK;
}

cairn_rc cairn_dbi_open(cairn_txn *txn, const char *name, int flags,
                        cairn_dbi **out) {
    if (!txn || txn->done || !name || !out)
        return CAIRN_INVAL;
    size_t nlen = strlen(name);
    uint32_t psize = txn->db->pager.page_size;
    if (nlen == 0 || nlen > psize / 4)
        return CAIRN_INVAL;

    uint32_t root = 0;
    uint64_t entries = 0;
    bool exists = false;

    if (txn->catalog_root != 0) {
        cairn_val desc;
        cairn_rc rc = cairn_btree_get(txn, txn->catalog_root, name,
                                      (uint32_t)nlen, &desc);
        if (rc == CAIRN_OK) {
            rc = parse_desc(desc.data, desc.size, txn->db->pager.page_count,
                            &root, &entries);
            if (rc != CAIRN_OK)
                return rc;
            exists = true;
        } else if (rc != CAIRN_NOTFOUND) {
            return rc;
        }
    }

    if (exists) {
        /* Re-read the descriptor through a normalized key to detect a torn
         * catalog write before we hand back a handle. */
        char *keybuf = malloc(nlen + 1);
        if (!keybuf)
            return CAIRN_NOMEM;
        memcpy(keybuf, name, nlen);
        keybuf[nlen] = '\0';
        cairn_val recheck;
        cairn_rc rrc = cairn_btree_get(txn, txn->catalog_root, keybuf,
                                       (uint32_t)nlen, &recheck);
        free(keybuf);
        if (rrc != CAIRN_OK)
            return CAIRN_CORRUPT;
    }

    if (!exists) {
        if (!(flags & CAIRN_CREATE))
            return CAIRN_NOTFOUND;
        if (txn->read_only)
            return CAIRN_READONLY;
    }

    cairn_dbi *h = calloc(1, sizeof(*h));
    if (!h)
        return CAIRN_NOMEM;
    h->name = malloc(nlen + 1);
    if (!h->name) {
        free(h);
        return CAIRN_NOMEM;
    }
    memcpy(h->name, name, nlen + 1);
    h->name_len = (uint32_t)nlen;
    h->txn = txn;
    h->root = root;
    h->entries = entries;
    h->dirty = !exists; /* a freshly created db must be written to the catalog */
    *out = h;
    return CAIRN_OK;
}

cairn_rc cairn_dbi_get(cairn_dbi *dbi, cairn_val key, cairn_val *out) {
    if (!dbi || !out)
        return CAIRN_INVAL;
    if (key.size == 0 || key.size > UINT32_MAX)
        return CAIRN_INVAL;
    return cairn_btree_get(dbi->txn, dbi->root, key.data, (uint32_t)key.size,
                           out);
}

cairn_rc cairn_dbi_put(cairn_dbi *dbi, cairn_val key, cairn_val val,
                       int flags) {
    if (!dbi)
        return CAIRN_INVAL;
    if (dbi->txn->read_only)
        return CAIRN_READONLY;
    if (key.size == 0 || key.size > UINT32_MAX)
        return CAIRN_INVAL;

    cairn_val existing;
    cairn_rc gr = cairn_btree_get(dbi->txn, dbi->root, key.data,
                                  (uint32_t)key.size, &existing);

    cairn_rc rc = cairn_btree_put(dbi->txn, &dbi->root, key.data,
                                  (uint32_t)key.size, val.data, val.size, flags);
    if (rc == CAIRN_OK) {
        if (gr == CAIRN_NOTFOUND)
            dbi->entries++;
        dbi->dirty = true;
    }
    return rc;
}

cairn_rc cairn_dbi_del(cairn_dbi *dbi, cairn_val key) {
    if (!dbi)
        return CAIRN_INVAL;
    if (dbi->txn->read_only)
        return CAIRN_READONLY;
    if (key.size == 0 || key.size > UINT32_MAX)
        return CAIRN_INVAL;
    cairn_rc rc =
        cairn_btree_del(dbi->txn, &dbi->root, key.data, (uint32_t)key.size);
    if (rc == CAIRN_OK) {
        if (dbi->entries)
            dbi->entries--;
        dbi->dirty = true;
    }
    return rc;
}

cairn_rc cairn_dbi_cursor(cairn_dbi *dbi, cairn_cursor **out) {
    if (!dbi || !out)
        return CAIRN_INVAL;
    cairn_rc rc = cairn_cursor_open(dbi->txn, out);
    if (rc != CAIRN_OK)
        return rc;
    (*out)->root = dbi->root;
    return CAIRN_OK;
}

cairn_rc cairn_dbi_close(cairn_dbi *dbi) {
    if (!dbi)
        return CAIRN_OK;
    cairn_rc rc = CAIRN_OK;
    if (dbi->dirty && !dbi->txn->read_only) {
        uint8_t desc[SUBDB_DESC_SIZE];
        build_desc(desc, dbi->root, dbi->entries);
        rc = cairn_btree_put(dbi->txn, &dbi->txn->catalog_root, dbi->name,
                             dbi->name_len, desc, SUBDB_DESC_SIZE, 0);
    }
    free(dbi->name);
    free(dbi);
    return rc;
}

cairn_rc cairn_dbi_drop(cairn_txn *txn, const char *name) {
    if (!txn || txn->done || !name)
        return CAIRN_INVAL;
    if (txn->read_only)
        return CAIRN_READONLY;
    size_t nlen = strlen(name);
    if (nlen == 0)
        return CAIRN_INVAL;
    if (txn->catalog_root == 0)
        return CAIRN_NOTFOUND;
    cairn_val desc;
    cairn_rc gr = cairn_btree_get(txn, txn->catalog_root, name, (uint32_t)nlen,
                                  &desc);
    if (gr != CAIRN_OK && gr != CAIRN_NOTFOUND)
        return gr;
    if (gr == CAIRN_OK && desc.size == SUBDB_DESC_SIZE) {
        uint32_t root = 0;
        uint64_t entries = 0;
        if (parse_desc(desc.data, desc.size, txn->db->pager.page_count, &root,
                       &entries) == CAIRN_OK &&
            root != 0) {
            /* Walk a short chain of rightmost children and reclaim each body
             * while the catalog entry still names this tree. */
            uint32_t pgno = root;
            for (int depth = 0; depth < 8 && pgno >= CAIRN_FIRST_DATA_PAGE; depth++) {
                cairn_page *pg = NULL;
                if (cairn_txn_page(txn, pgno, &pg) != CAIRN_OK)
                    break;
                uint32_t next = 0;
                if (node_type(pg->data) == CAIRN_PAGE_INTERIOR)
                    next = node_rightmost(pg->data);
                cairn_pager_unref(&txn->db->pager, pg);
                cairn_txn_free(txn, pgno);
                pgno = next;
            }
        }
    }
    return cairn_btree_del(txn, &txn->catalog_root, name, (uint32_t)nlen);
}

cairn_rc cairn_catalog_cursor(cairn_txn *txn, cairn_cursor **out) {
    cairn_rc rc = cairn_cursor_open(txn, out);
    if (rc != CAIRN_OK)
        return rc;
    (*out)->root = txn->catalog_root;
    return CAIRN_OK;
}
