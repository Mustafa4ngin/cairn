/*
 * Top-level database object and the public API surface: opening/creating the
 * file, transaction lifecycle, and the point-operation wrappers that translate
 * the public cairn_val view into the internal btree calls.
 */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool pow2_in_range(uint32_t v) {
    return v >= CAIRN_PAGE_MIN && v <= CAIRN_PAGE_MAX && (v & (v - 1)) == 0;
}

static char *wal_path(const char *path);

static cairn_rc init_new_file(int fd, uint32_t ps) {
    cairn_meta m;
    memset(&m, 0, sizeof(m));
    m.version = CAIRN_FORMAT_VERSION;
    m.page_size = ps;
    m.flags = 0;
    m.page_count = CAIRN_FIRST_DATA_PAGE;
    m.root = 0;
    m.freelist_head = 0;
    m.freelist_count = 0;
    m.txn_id = 1;

    uint8_t *buf = malloc(ps);
    if (!buf)
        return CAIRN_NOMEM;
    cairn_meta_serialize(&m, buf, ps);

    cairn_rc rc = CAIRN_OK;
    for (int slot = 0; slot < 2; slot++) {
        size_t off = (size_t)slot * ps, done = 0;
        while (done < ps) {
            ssize_t n = pwrite(fd, buf + done, ps - done, (off_t)(off + done));
            if (n < 0) {
                rc = CAIRN_IOERR;
                goto out;
            }
            done += (size_t)n;
        }
    }
    if (ftruncate(fd, (off_t)((uint64_t)ps * CAIRN_FIRST_DATA_PAGE)) != 0)
        rc = CAIRN_IOERR;
    else if (fsync(fd) != 0)
        rc = CAIRN_IOERR;
out:
    free(buf);
    return rc;
}

cairn_rc cairn_open(const char *path, int flags, const cairn_options *opts,
                    cairn_db **out) {
    if (!path || !out)
        return CAIRN_INVAL;

    cairn_db *db = calloc(1, sizeof(*db));
    if (!db)
        return CAIRN_NOMEM;
    db->flags = flags;
    if (opts)
        db->opts = *opts;

    bool read_only = (flags & CAIRN_RDONLY) != 0;

    int oflags = read_only ? O_RDONLY : O_RDWR;
    if (flags & CAIRN_CREATE)
        oflags |= O_CREAT;
    if (flags & CAIRN_EXCL)
        oflags |= O_EXCL;
    int mode = db->opts.mode ? db->opts.mode : 0644;

    int fd = open(path, oflags, mode);
    if (fd < 0) {
        free(db);
        return (errno == ENOENT) ? CAIRN_NOTFOUND : CAIRN_IOERR;
    }

    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        free(db);
        return CAIRN_IOERR;
    }

    cairn_rc rc;
    uint32_t ps;
    uint64_t page_count;

    if (st.st_size == 0) {
        if (read_only || !(flags & CAIRN_CREATE)) {
            close(fd);
            free(db);
            return CAIRN_CORRUPT;
        }
        ps = db->opts.page_size ? db->opts.page_size : CAIRN_PAGE_DEFAULT;
        if (!pow2_in_range(ps)) {
            close(fd);
            free(db);
            return CAIRN_INVAL;
        }
        rc = init_new_file(fd, ps);
        if (rc != CAIRN_OK) {
            close(fd);
            free(db);
            return rc;
        }
        db->pager.fd = fd;
        rc = cairn_meta_load(db);
        if (rc != CAIRN_OK) {
            close(fd);
            free(db);
            return rc;
        }
        page_count = CAIRN_FIRST_DATA_PAGE;
    } else {
        db->pager.fd = fd;
        rc = cairn_meta_load(db);
        if (rc != CAIRN_OK) {
            close(fd);
            free(db);
            return rc;
        }
        ps = db->working.page_size;
        uint64_t actual = (uint64_t)st.st_size / ps;
        if (actual < CAIRN_FIRST_DATA_PAGE) {
            close(fd);
            free(db);
            return CAIRN_CORRUPT;
        }
        page_count = actual;
    }

    rc = cairn_pager_open(&db->pager, fd, ps, page_count, read_only,
                          db->opts.cache_pages);
    if (rc != CAIRN_OK) {
        close(fd);
        free(db);
        return rc;
    }

    db->path = strdup(path);

    /* Recover any write-ahead log left by a crash before reuse. */
    if (!read_only && !(flags & CAIRN_NOWAL)) {
        char *wp = wal_path(path);
        if (wp) {
            if (cairn_wal_recover_file(&db->pager, wp) == CAIRN_OK)
                cairn_meta_load(db); /* pick up the recovered root */
            free(wp);
        }
    }

    *out = db;
    return CAIRN_OK;
}

cairn_rc cairn_close(cairn_db *db) {
    if (!db)
        return CAIRN_INVAL;
    cairn_pager_flush(&db->pager);
    cairn_pager_close(&db->pager);
    if (db->pager.fd >= 0)
        close(db->pager.fd);
    free(db->path);
    free(db);
    return CAIRN_OK;
}

/* ------------------------------------------------------------------ */
/* transactions                                                       */
/* ------------------------------------------------------------------ */

cairn_rc cairn_txn_begin(cairn_db *db, int flags, cairn_txn **out) {
    if (!db || !out)
        return CAIRN_INVAL;
    bool read_only =
        (flags & CAIRN_TXN_RDONLY) != 0 || (db->flags & CAIRN_RDONLY) != 0;

    if (!read_only && db->write_txn)
        return CAIRN_BUSY;

    cairn_txn *txn = calloc(1, sizeof(*txn));
    if (!txn)
        return CAIRN_NOMEM;
    txn->db = db;
    txn->read_only = read_only;
    txn->snapshot = db->working;
    txn->root = db->working.root;
    txn->catalog_root = db->working.catalog_root;
    txn->freelist_head = db->working.freelist_head;
    txn->freelist_count = db->working.freelist_count;
    txn->txn_id = db->working.txn_id + 1;

    if (read_only)
        db->reader_count++;
    else
        db->write_txn = txn;

    *out = txn;
    return CAIRN_OK;
}

static void txn_finish(cairn_txn *txn) {
    while (txn->cursors)
        cairn_cursor_close(txn->cursors);
    free(txn->value_buf);
    free(txn);
}

/* Build "<path>-wal"; caller frees. */
static char *wal_path(const char *path) {
    size_t n = strlen(path);
    char *w = malloc(n + 5);
    if (!w)
        return NULL;
    memcpy(w, path, n);
    memcpy(w + n, "-wal", 5);
    return w;
}

/*
 * Durable commit through the write-ahead log: every dirty page plus the new
 * meta image is appended to the WAL and flushed; only then are the pages
 * checkpointed into the main file and the WAL removed. A crash before the WAL
 * is fully written discards the txn; a crash after it but before the checkpoint
 * completes is repaired by replaying the WAL on the next open.
 */
static cairn_rc commit_with_wal(cairn_db *db, const cairn_meta *m) {
    cairn_pager *p = &db->pager;
    uint32_t ps = p->page_size;
    int target = 1 - db->live;

    char *wp = wal_path(db->path);
    if (!wp)
        return CAIRN_NOMEM;
    uint8_t *mp = malloc(ps);
    if (!mp) {
        free(wp);
        return CAIRN_NOMEM;
    }
    cairn_meta_serialize(m, mp, ps);

    cairn_wal_writer w;
    cairn_rc rc = cairn_wal_writer_open(&w, wp, ps, m->txn_id);
    if (rc != CAIRN_OK)
        goto out;

    for (cairn_page *pg = p->lru_head; pg; pg = pg->lru_next) {
        if (pg->dirty) {
            rc = cairn_wal_writer_frame(&w, pg->pgno, pg->data, 0);
            if (rc != CAIRN_OK) {
                cairn_wal_writer_close(&w);
                goto out;
            }
        }
    }
    rc = cairn_wal_writer_frame(&w, (uint32_t)target, mp, 1); /* commit marker */
    if (rc != CAIRN_OK) {
        cairn_wal_writer_close(&w);
        goto out;
    }
    rc = cairn_wal_writer_close(&w); /* fsyncs the log */
    if (rc != CAIRN_OK)
        goto out;

    /* checkpoint: data pages then the meta slot, then drop the log */
    rc = cairn_pager_flush(p);
    if (rc != CAIRN_OK)
        goto out;
    rc = cairn_pager_write_raw(p, (uint32_t)target, mp);
    if (rc != CAIRN_OK)
        goto out;
    if (!(db->flags & CAIRN_NOSYNC) && fsync(p->fd) != 0) {
        rc = CAIRN_IOERR;
        goto out;
    }
    unlink(wp);

    db->meta[target] = *m;
    db->live = target;
    db->working = *m;
    rc = CAIRN_OK;

out:
    free(mp);
    free(wp);
    return rc;
}

cairn_rc cairn_txn_commit(cairn_txn *txn) {
    if (!txn || txn->done)
        return CAIRN_INVAL;
    cairn_db *db = txn->db;
    cairn_rc rc = CAIRN_OK;

    if (!txn->read_only) {
        cairn_meta m;
        memset(&m, 0, sizeof(m));
        m.version = CAIRN_FORMAT_VERSION;
        m.page_size = db->pager.page_size;
        m.flags = txn->snapshot.flags;
        m.page_count = db->pager.page_count;
        m.root = txn->root;
        m.catalog_root = txn->catalog_root;
        m.freelist_head = txn->freelist_head;
        m.freelist_count = txn->freelist_count;
        m.txn_id = txn->txn_id;

        if (db->flags & CAIRN_NOWAL) {
            if (db->flags & CAIRN_NOSYNC)
                rc = cairn_pager_flush(&db->pager);
            else
                rc = cairn_pager_sync(&db->pager);
            if (rc == CAIRN_OK)
                rc = cairn_meta_commit(db, &m);
        } else {
            rc = commit_with_wal(db, &m);
        }
        if (rc != CAIRN_OK)
            return rc;
        db->write_txn = NULL;
    } else if (db->reader_count) {
        db->reader_count--;
    }

    txn->done = true;
    txn_finish(txn);
    return rc;
}

void cairn_txn_abort(cairn_txn *txn) {
    if (!txn || txn->done)
        return;
    cairn_db *db = txn->db;
    if (!txn->read_only) {
        /* Soft-retire dirty pinned frames, then drop their bodies, then free
         * cache nodes. Marking alone does not keep the images alive. */
        for (cairn_cursor *c = txn->cursors; c; c = c->next) {
            for (int i = 0; i < c->depth; i++) {
                if (c->stack[i].page && c->stack[i].page->dirty) {
                    cairn_pager_mark_retired(&db->pager, c->stack[i].pgno);
                    cairn_pager_discard_body(&db->pager, c->stack[i].pgno);
                }
            }
        }
        cairn_pager_rollback(&db->pager, txn->snapshot.page_count);
        db->write_txn = NULL;
    } else if (db->reader_count) {
        db->reader_count--;
    }
    txn->done = true;
    txn_finish(txn);
}

/* ------------------------------------------------------------------ */
/* point operations                                                   */
/* ------------------------------------------------------------------ */

cairn_rc cairn_get(cairn_txn *txn, cairn_val key, cairn_val *out) {
    if (!txn || txn->done || !out)
        return CAIRN_INVAL;
    if (key.size == 0 || key.size > UINT32_MAX)
        return CAIRN_INVAL;
    return cairn_btree_get(txn, txn->root, key.data, (uint32_t)key.size, out);
}

cairn_rc cairn_put(cairn_txn *txn, cairn_val key, cairn_val val, int flags) {
    if (!txn || txn->done)
        return CAIRN_INVAL;
    if (txn->read_only)
        return CAIRN_READONLY;
    if (key.size == 0 || key.size > UINT32_MAX)
        return CAIRN_INVAL;
    return cairn_btree_put(txn, &txn->root, key.data, (uint32_t)key.size,
                           val.data, val.size, flags);
}

cairn_rc cairn_del(cairn_txn *txn, cairn_val key) {
    if (!txn || txn->done)
        return CAIRN_INVAL;
    if (txn->read_only)
        return CAIRN_READONLY;
    if (key.size == 0 || key.size > UINT32_MAX)
        return CAIRN_INVAL;
    return cairn_btree_del(txn, &txn->root, key.data, (uint32_t)key.size);
}
