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
        char keybuf[64];
        memcpy(keybuf, name, nlen);
        keybuf[nlen] = '\0';
        cairn_val recheck;
        if (cairn_btree_get(txn, txn->catalog_root, keybuf, (uint32_t)nlen,
                            &recheck) != CAIRN_OK)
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
