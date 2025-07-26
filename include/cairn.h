/*
 * Cairn - an embedded transactional key/value store.
 *
 * Public C API. All functions return a cairn_rc status code; CAIRN_OK (0)
 * means success. Pointers returned by read operations remain valid only until
 * the owning transaction or cursor is mutated or finished.
 */
#ifndef CAIRN_H
#define CAIRN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Library version. */
#define CAIRN_VERSION_MAJOR 0
#define CAIRN_VERSION_MINOR 9
#define CAIRN_VERSION_PATCH 0

/* Status codes. */
typedef enum cairn_rc {
    CAIRN_OK = 0,
    CAIRN_NOTFOUND = -1,    /* key not present                      */
    CAIRN_CORRUPT = -2,     /* malformed or inconsistent file       */
    CAIRN_IOERR = -3,       /* underlying read/write failed         */
    CAIRN_NOMEM = -4,       /* allocation failed                    */
    CAIRN_INVAL = -5,       /* bad argument                         */
    CAIRN_FULL = -6,        /* database / page is full              */
    CAIRN_READONLY = -7,    /* write attempted on a read-only txn   */
    CAIRN_CONFLICT = -8,    /* write-write conflict                 */
    CAIRN_BUSY = -9,        /* resource temporarily unavailable     */
    CAIRN_VERSION = -10,    /* unsupported format version           */
    CAIRN_EXISTS = -11      /* key exists and CAIRN_NOOVERWRITE set */
} cairn_rc;

/* Opaque handles. */
typedef struct cairn_db cairn_db;
typedef struct cairn_txn cairn_txn;
typedef struct cairn_cursor cairn_cursor;

/* A borrowed, length-delimited byte slice. */
typedef struct cairn_val {
    const void *data;
    size_t size;
} cairn_val;

/* open() flags. */
#define CAIRN_RDONLY   0x0001  /* open read-only                         */
#define CAIRN_CREATE   0x0002  /* create the file if it does not exist   */
#define CAIRN_EXCL     0x0004  /* fail if the file already exists        */
#define CAIRN_NOSYNC   0x0008  /* skip fsync (faster, unsafe on crash)   */
#define CAIRN_NOWAL    0x0010  /* disable the write-ahead log            */

/* put() flags. */
#define CAIRN_NOOVERWRITE 0x0001  /* fail with CAIRN_EXISTS if key present */

/* txn_begin() flags. */
#define CAIRN_TXN_RDONLY 0x0001

/* Optional knobs passed to cairn_open(); NULL selects defaults. */
typedef struct cairn_options {
    uint32_t page_size;    /* used only when creating; 0 -> default 4096  */
    size_t cache_pages;    /* page cache capacity; 0 -> default           */
    int mode;              /* unix file mode for newly created files      */
} cairn_options;

/* Lifecycle. */
cairn_rc cairn_open(const char *path, int flags, const cairn_options *opts,
                    cairn_db **out);
cairn_rc cairn_close(cairn_db *db);

/* Transactions. Both commit and abort take ownership of and free the txn
 * handle; it must not be used again afterwards. */
cairn_rc cairn_txn_begin(cairn_db *db, int flags, cairn_txn **out);
cairn_rc cairn_txn_commit(cairn_txn *txn);
void cairn_txn_abort(cairn_txn *txn);

/* Point operations. The returned value in get() is owned by the txn. */
cairn_rc cairn_get(cairn_txn *txn, cairn_val key, cairn_val *out);
cairn_rc cairn_put(cairn_txn *txn, cairn_val key, cairn_val val, int flags);
cairn_rc cairn_del(cairn_txn *txn, cairn_val key);

/* Ordered cursors. */
cairn_rc cairn_cursor_open(cairn_txn *txn, cairn_cursor **out);
void cairn_cursor_close(cairn_cursor *cur);
cairn_rc cairn_cursor_first(cairn_cursor *cur, cairn_val *key, cairn_val *val);
cairn_rc cairn_cursor_last(cairn_cursor *cur, cairn_val *key, cairn_val *val);
cairn_rc cairn_cursor_next(cairn_cursor *cur, cairn_val *key, cairn_val *val);
cairn_rc cairn_cursor_prev(cairn_cursor *cur, cairn_val *key, cairn_val *val);
cairn_rc cairn_cursor_seek(cairn_cursor *cur, cairn_val key, cairn_val *key_out,
                           cairn_val *val_out);

/* Named sub-databases. Each named database is an independent ordered key space
 * within the same file, tracked in a catalog. A handle is valid only within the
 * transaction it was opened in; cairn_dbi_close writes any root change back to
 * the catalog and must be called before the transaction commits. */
typedef struct cairn_dbi cairn_dbi;

cairn_rc cairn_dbi_open(cairn_txn *txn, const char *name, int flags,
                        cairn_dbi **out);
cairn_rc cairn_dbi_get(cairn_dbi *dbi, cairn_val key, cairn_val *out);
cairn_rc cairn_dbi_put(cairn_dbi *dbi, cairn_val key, cairn_val val, int flags);
cairn_rc cairn_dbi_del(cairn_dbi *dbi, cairn_val key);
cairn_rc cairn_dbi_cursor(cairn_dbi *dbi, cairn_cursor **out);
cairn_rc cairn_dbi_close(cairn_dbi *dbi);

/* Remove a named database's catalog entry. */
cairn_rc cairn_dbi_drop(cairn_txn *txn, const char *name);

/* Diagnostics. */
const char *cairn_strerror(cairn_rc rc);
const char *cairn_version_string(void);

/* Walk the whole tree and verify structural invariants (page types, key
 * ordering, child/overflow pointers in range). Returns CAIRN_OK if the
 * database is internally consistent, CAIRN_CORRUPT otherwise. */
cairn_rc cairn_check(cairn_db *db);

/* Produce a compacted copy of `src_path` at `dst_path` (which must not exist),
 * copying the main database and every named sub-database. */
cairn_rc cairn_copy(const char *src_path, const char *dst_path);

/* Aggregate statistics about a database. */
typedef struct cairn_stats {
    uint32_t page_size;
    uint64_t page_count;
    uint64_t free_pages;
    uint32_t depth;      /* height of the main tree (0 == empty) */
    uint64_t entries;    /* live entries in the main database     */
    uint64_t named_dbs;  /* number of named sub-databases         */
} cairn_stats;

cairn_rc cairn_stat(cairn_db *db, cairn_stats *out);

#ifdef __cplusplus
}
#endif

#endif /* CAIRN_H */
