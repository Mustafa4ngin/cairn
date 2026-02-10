/*
 * cairn_stat: collect summary statistics by traversing the main tree (for the
 * entry count and height) and the catalog (for the number of named databases).
 */
#include "cairn_internal.h"

#define STAT_MAX_DEPTH 64

static uint32_t tree_depth(cairn_txn *txn, uint32_t root) {
    cairn_pager *p = &txn->db->pager;
    uint32_t psize = p->page_size;
    uint32_t pgno = root;
    uint32_t depth = 0;
    while (pgno != 0 && depth < STAT_MAX_DEPTH) {
        cairn_page *pg;
        if (cairn_txn_page(txn, pgno, &pg) != CAIRN_OK)
            break;
        depth++;
        if (node_type(pg->data) == CAIRN_PAGE_LEAF) {
            cairn_pager_unref(p, pg);
            break;
        }
        uint32_t child;
        cairn_rc rc = CAIRN_OK;
        int n = node_ncells(pg->data);
        if (n > 0) {
            interior_cell c;
            rc = node_get_interior(pg->data, psize, 0, &c);
            child = c.child;
        } else {
            child = node_rightmost(pg->data);
        }
        cairn_pager_unref(p, pg);
        if (rc != CAIRN_OK || child < CAIRN_FIRST_DATA_PAGE ||
            child >= p->page_count)
            break;
        pgno = child;
    }
    return depth;
}

static uint64_t count_cursor(cairn_cursor *cur) {
    uint64_t n = 0;
    cairn_val k, v;
    for (cairn_rc rc = cairn_cursor_first(cur, &k, &v); rc == CAIRN_OK;
         rc = cairn_cursor_next(cur, &k, &v))
        n++;
    return n;
}

cairn_rc cairn_stat(cairn_db *db, cairn_stats *out) {
    if (!db || !out)
        return CAIRN_INVAL;
    out->page_size = db->pager.page_size;
    out->page_count = db->pager.page_count;
    out->free_pages = db->working.freelist_count;
    out->depth = 0;
    out->entries = 0;
    out->named_dbs = 0;

    cairn_txn *txn;
    cairn_rc rc = cairn_txn_begin(db, CAIRN_TXN_RDONLY, &txn);
    if (rc != CAIRN_OK)
        return rc;

    out->depth = tree_depth(txn, txn->root);

    cairn_cursor *cur;
    if (cairn_cursor_open(txn, &cur) == CAIRN_OK) {
        out->entries = count_cursor(cur);
        cairn_cursor_close(cur);
    }
    cairn_cursor *cat;
    if (cairn_catalog_cursor(txn, &cat) == CAIRN_OK) {
        out->named_dbs = count_cursor(cat);
        cairn_cursor_close(cat);
    }

    cairn_txn_commit(txn);
    return CAIRN_OK;
}
