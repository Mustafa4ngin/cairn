/*
 * cairn_copy: produce a freshly compacted database by reading every entry from
 * a source file and re-inserting it into a brand new file. Because the new tree
 * is built from scratch, it has no fragmentation or stranded free pages. Both
 * the main database and all named sub-databases are copied.
 */
#include "cairn_internal.h"

#include <stdlib.h>
#include <string.h>

static cairn_rc copy_tree(cairn_cursor *src, cairn_txn *dst, uint32_t *dst_root,
                          cairn_dbi *dst_dbi) {
    cairn_val k, v;
    cairn_rc rc = cairn_cursor_first(src, &k, &v);
    while (rc == CAIRN_OK) {
        if (dst_dbi)
            rc = cairn_dbi_put(dst_dbi, k, v, 0);
        else
            rc = cairn_btree_put(dst, dst_root, k.data, (uint32_t)k.size,
                                 v.data, v.size, 0);
        if (rc != CAIRN_OK)
            return rc;
        rc = cairn_cursor_next(src, &k, &v);
    }
    return (rc == CAIRN_NOTFOUND) ? CAIRN_OK : rc;
}

cairn_rc cairn_copy(const char *src_path, const char *dst_path) {
    cairn_db *src;
    cairn_rc rc = cairn_open(src_path, CAIRN_RDONLY, NULL, &src);
    if (rc != CAIRN_OK)
        return rc;

    cairn_options o;
    memset(&o, 0, sizeof(o));
    o.page_size = src->working.page_size;

    cairn_db *dst;
    rc = cairn_open(dst_path, CAIRN_CREATE | CAIRN_EXCL, &o, &dst);
    if (rc != CAIRN_OK) {
        cairn_close(src);
        return rc;
    }

    cairn_txn *st = NULL, *dt = NULL;
    cairn_cursor *sc = NULL;
    if ((rc = cairn_txn_begin(src, CAIRN_TXN_RDONLY, &st)) != CAIRN_OK)
        goto done;
    if ((rc = cairn_txn_begin(dst, 0, &dt)) != CAIRN_OK)
        goto done;

    /* main database */
    if ((rc = cairn_cursor_open(st, &sc)) != CAIRN_OK)
        goto done;
    rc = copy_tree(sc, dt, &dt->root, NULL);
    cairn_cursor_close(sc);
    sc = NULL;
    if (rc != CAIRN_OK)
        goto done;

    /* named sub-databases */
    cairn_cursor *cat;
    if (cairn_catalog_cursor(st, &cat) == CAIRN_OK) {
        cairn_val name, desc;
        for (cairn_rc cr = cairn_cursor_first(cat, &name, &desc);
             cr == CAIRN_OK; cr = cairn_cursor_next(cat, &name, &desc)) {
            if (name.size == 0 || name.size > 255)
                continue;
            char nm[256];
            memcpy(nm, name.data, name.size);
            nm[name.size] = 0;

            cairn_dbi *sh, *dh;
            if (cairn_dbi_open(st, nm, 0, &sh) != CAIRN_OK)
                continue;
            if (cairn_dbi_open(dt, nm, CAIRN_CREATE, &dh) != CAIRN_OK) {
                cairn_dbi_close(sh);
                continue;
            }
            cairn_cursor *subc;
            if (cairn_dbi_cursor(sh, &subc) == CAIRN_OK) {
                rc = copy_tree(subc, dt, NULL, dh);
                cairn_cursor_close(subc);
            }
            cairn_dbi_close(dh);
            cairn_dbi_close(sh);
            if (rc != CAIRN_OK)
                break;
        }
        cairn_cursor_close(cat);
    }

done:
    if (sc)
        cairn_cursor_close(sc);
    if (st)
        cairn_txn_commit(st);
    if (dt) {
        if (rc == CAIRN_OK)
            rc = cairn_txn_commit(dt);
        else
            cairn_txn_abort(dt);
    }
    cairn_close(dst);
    cairn_close(src);
    return rc;
}
