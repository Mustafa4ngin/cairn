/*
 * Cairn internals shared across the implementation translation units.
 * Nothing here is part of the public ABI.
 */
#ifndef CAIRN_INTERNAL_H
#define CAIRN_INTERNAL_H

#include "cairn.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* On-disk constants                                                  */
/* ------------------------------------------------------------------ */

#define CAIRN_MAGIC      "CairnDB\0"   /* 8 bytes, NUL included */
#define CAIRN_MAGIC_LEN  8
#define CAIRN_WAL_MAGIC  "CairnWAL"
#define CAIRN_WAL_MAGIC_LEN 8

#define CAIRN_FORMAT_VERSION 1u

#define CAIRN_PAGE_MIN     512u
/* Cell offsets are stored as uint16, so a page cannot exceed 32768 bytes
 * (offsets and cell_top must remain representable). */
#define CAIRN_PAGE_MAX     32768u
#define CAIRN_PAGE_DEFAULT 4096u

#define CAIRN_META_A 0u
#define CAIRN_META_B 1u
#define CAIRN_FIRST_DATA_PAGE 2u

/* page_hdr.type values */
enum cairn_page_type {
    CAIRN_PAGE_FREE = 0,
    CAIRN_PAGE_LEAF = 1,
    CAIRN_PAGE_INTERIOR = 2,
    CAIRN_PAGE_OVERFLOW = 3,
    CAIRN_PAGE_FREELIST = 4,
    CAIRN_PAGE_META = 5
};

/* Field offsets within a meta page (see docs/DESIGN.md). */
enum {
    META_OFF_MAGIC = 0,
    META_OFF_VERSION = 8,
    META_OFF_PAGE_SIZE = 12,
    META_OFF_FLAGS = 16,
    META_OFF_PAGE_COUNT = 20,
    META_OFF_ROOT = 28,
    META_OFF_FREELIST_HEAD = 32,
    META_OFF_FREELIST_COUNT = 36,
    META_OFF_TXN_ID = 44,
    META_OFF_RESERVED = 52,
    META_OFF_CHECKSUM = 56,
    META_SIZE = 60
};

/* page_hdr field offsets */
enum {
    PH_OFF_TYPE = 0,
    PH_OFF_FLAGS = 1,
    PH_OFF_NCELLS = 2,
    PH_OFF_CELL_TOP = 4,
    PH_OFF_FRAG = 6,
    PH_OFF_NEXT = 8,
    PAGE_HDR_SIZE = 12
};

/* Overflow pages reuse the (otherwise unused) ncells slot to record how many
 * payload bytes this page carries, so a chain can be streamed without first
 * computing the total length. */
#define OVF_OFF_PAYLOAD_LEN PH_OFF_NCELLS

/* For interior pages the rightmost child sits directly after the header. */
#define INTERIOR_RIGHTMOST_OFF PAGE_HDR_SIZE
#define INTERIOR_PTR_ARRAY_OFF (PAGE_HDR_SIZE + 4)
#define LEAF_PTR_ARRAY_OFF PAGE_HDR_SIZE

/* leaf cell_flags bits */
#define CELL_FLAG_INLINE 0x01
#define CELL_FLAG_COMPRESSED 0x02 /* overflow payload is lz-compressed */

/* ------------------------------------------------------------------ */
/* In-memory parsed meta                                              */
/* ------------------------------------------------------------------ */

typedef struct cairn_meta {
    uint32_t version;
    uint32_t page_size;
    uint32_t flags;
    uint64_t page_count;
    uint32_t root;
    uint32_t freelist_head;
    uint64_t freelist_count;
    uint64_t txn_id;
    uint32_t catalog_root;   /* root of the named-database catalog, or 0 */
} cairn_meta;

/* The reserved meta slot holds the catalog root. */
#define META_OFF_CATALOG META_OFF_RESERVED

/* ------------------------------------------------------------------ */
/* Page cache                                                         */
/* ------------------------------------------------------------------ */

typedef struct cairn_page {
    uint32_t pgno;            /* page number in the file               */
    uint8_t *data;            /* page_size bytes                       */
    int refs;                 /* outstanding pins                      */
    bool dirty;               /* needs to be written back              */
    bool retired;             /* set when body was recycled; soft flag */
    uint64_t lru_tick;        /* for cache eviction                    */
    struct cairn_page *hash_next;
    struct cairn_page *lru_prev, *lru_next;
} cairn_page;

typedef struct cairn_pager {
    int fd;
    uint32_t page_size;
    uint64_t page_count;      /* pages currently in the file           */
    int flags;                /* open flags                            */
    bool read_only;

    /* page cache */
    cairn_page **hash;        /* open-addressed buckets                */
    size_t hash_size;
    size_t cache_count;
    size_t cache_cap;
    cairn_page *lru_head, *lru_tail;
    uint64_t lru_clock;

    struct cairn_wal *wal;
} cairn_pager;

/* ------------------------------------------------------------------ */
/* Database, transaction, cursor                                      */
/* ------------------------------------------------------------------ */

#define CAIRN_CURSOR_MAX_DEPTH 32

struct cairn_db {
    cairn_pager pager;
    cairn_meta meta[2];       /* the two meta slots, as last read      */
    int live;                 /* which meta slot is current (0/1)      */
    cairn_meta working;       /* committed snapshot of current meta    */
    char *path;
    int flags;
    cairn_options opts;
    cairn_txn *write_txn;     /* the single active writer, if any      */
    uint64_t reader_count;
};

/* One level of a cursor's path from root to leaf. */
typedef struct cairn_cursor_frame {
    uint32_t pgno;
    cairn_page *page;
    int index;                /* current cell index on this page       */
} cairn_cursor_frame;

struct cairn_txn {
    cairn_db *db;
    bool read_only;
    bool done;
    cairn_meta snapshot;      /* meta seen at begin time               */
    uint32_t root;            /* working root for this txn             */
    uint32_t catalog_root;    /* working catalog root                  */
    uint32_t freelist_head;   /* working freelist trunk                */
    uint64_t freelist_count;  /* working count of free pages           */
    uint64_t txn_id;
    /* scratch buffer used to materialize spilled values for get() */
    uint8_t *value_buf;
    size_t value_buf_cap;
    cairn_cursor *cursors;    /* intrusive list of open cursors        */
};

struct cairn_cursor {
    cairn_txn *txn;
    cairn_cursor *next;       /* link in txn->cursors                  */
    uint32_t root;           /* tree this cursor walks                 */
    int depth;                /* number of valid frames                */
    bool valid;               /* positioned on a live entry            */
    cairn_cursor_frame stack[CAIRN_CURSOR_MAX_DEPTH];
    /* scratch for returning keys that span the page in odd ways */
    uint8_t *key_buf;
    size_t key_buf_cap;
};

/* ------------------------------------------------------------------ */
/* util.c                                                             */
/* ------------------------------------------------------------------ */

static inline uint16_t cairn_get_u16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static inline uint32_t cairn_get_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
static inline uint64_t cairn_get_u64(const uint8_t *p) {
    return (uint64_t)cairn_get_u32(p) | ((uint64_t)cairn_get_u32(p + 4) << 32);
}
static inline void cairn_put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static inline void cairn_put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
static inline void cairn_put_u64(uint8_t *p, uint64_t v) {
    cairn_put_u32(p, (uint32_t)v);
    cairn_put_u32(p + 4, (uint32_t)(v >> 32));
}

/* LEB128 varints. Return number of bytes consumed/produced, or 0 on error. */
int cairn_varint_decode(const uint8_t *p, const uint8_t *end, uint64_t *out);
int cairn_varint_encode(uint8_t *p, uint8_t *end, uint64_t v);
int cairn_varint_len(uint64_t v);

uint32_t cairn_crc32(uint32_t seed, const void *data, size_t len);

/* ------------------------------------------------------------------ */
/* pager.c                                                            */
/* ------------------------------------------------------------------ */

cairn_rc cairn_pager_open(cairn_pager *p, int fd, uint32_t page_size,
                          uint64_t page_count, bool read_only,
                          size_t cache_cap);
void cairn_pager_close(cairn_pager *p);

/* Fetch page `pgno`, reading it from disk on a cache miss. The returned page
 * is pinned; release it with cairn_pager_unref. */
cairn_rc cairn_pager_get(cairn_pager *p, uint32_t pgno, cairn_page **out);

/* Append a fresh, zero-filled page to the file and return it pinned & dirty. */
cairn_rc cairn_pager_get_new(cairn_pager *p, cairn_page **out);

void cairn_pager_ref(cairn_page *pg);
void cairn_pager_unref(cairn_pager *p, cairn_page *pg);
void cairn_pager_mark_dirty(cairn_pager *p, cairn_page *pg);
void cairn_pager_discard_body(cairn_pager *p, uint32_t pgno);
void cairn_pager_discard_body_min(cairn_pager *p, uint32_t pgno, int min_refs);
void cairn_pager_mark_retired(cairn_pager *p, uint32_t pgno);
cairn_rc cairn_pager_reload_if_empty(cairn_pager *p, cairn_page *pg);

/* Write all dirty pages back; sync flushes them to stable storage. */
cairn_rc cairn_pager_flush(cairn_pager *p);
cairn_rc cairn_pager_sync(cairn_pager *p);

/* Raw, cache-bypassing access used by the meta layer. */
cairn_rc cairn_pager_read_raw(cairn_pager *p, uint32_t pgno, uint8_t *buf);
cairn_rc cairn_pager_write_raw(cairn_pager *p, uint32_t pgno,
                               const uint8_t *buf);

/* ------------------------------------------------------------------ */
/* meta.c                                                             */
/* ------------------------------------------------------------------ */

/* Parse and validate a meta image (magic, version, page_size, checksum). */
cairn_rc cairn_meta_parse(const uint8_t *buf, cairn_meta *out);
void cairn_meta_serialize(const cairn_meta *m, uint8_t *page, uint32_t psize);

/* Read both meta slots from the file, choosing the valid one with the highest
 * txn_id. On success fills db->meta[], db->live and db->working. */
cairn_rc cairn_meta_load(cairn_db *db);

/* Write `m` into the meta slot not currently live, then advance db->live. */
cairn_rc cairn_meta_commit(cairn_db *db, const cairn_meta *m);

/* ------------------------------------------------------------------ */
/* node.c - page/cell access shared by btree and cursor               */
/* ------------------------------------------------------------------ */

typedef struct leaf_cell {
    const uint8_t *key;
    uint32_t key_len;
    uint64_t val_len;       /* logical value length (uncompressed)   */
    uint64_t stored_len;    /* bytes actually in the overflow chain  */
    uint8_t flags;
    bool compressed;            /* overflow payload is lz-compressed   */
    const uint8_t *inline_val;  /* valid iff flags & CELL_FLAG_INLINE */
    uint32_t overflow;          /* first overflow page otherwise      */
} leaf_cell;

typedef struct interior_cell {
    const uint8_t *key;
    uint32_t key_len;
    uint32_t child;
} interior_cell;

/* Header field accessors. */
static inline uint8_t node_type(const uint8_t *pg) { return pg[PH_OFF_TYPE]; }
static inline void node_set_type(uint8_t *pg, uint8_t t) { pg[PH_OFF_TYPE] = t; }
static inline uint16_t node_ncells(const uint8_t *pg) {
    return cairn_get_u16(pg + PH_OFF_NCELLS);
}
static inline void node_set_ncells(uint8_t *pg, uint16_t n) {
    cairn_put_u16(pg + PH_OFF_NCELLS, n);
}
static inline uint16_t node_cell_top(const uint8_t *pg) {
    return cairn_get_u16(pg + PH_OFF_CELL_TOP);
}
static inline void node_set_cell_top(uint8_t *pg, uint16_t v) {
    cairn_put_u16(pg + PH_OFF_CELL_TOP, v);
}
static inline uint16_t node_frag(const uint8_t *pg) {
    return cairn_get_u16(pg + PH_OFF_FRAG);
}
static inline void node_set_frag(uint8_t *pg, uint16_t v) {
    cairn_put_u16(pg + PH_OFF_FRAG, v);
}
static inline uint32_t node_next(const uint8_t *pg) {
    return cairn_get_u32(pg + PH_OFF_NEXT);
}
static inline void node_set_next(uint8_t *pg, uint32_t v) {
    cairn_put_u32(pg + PH_OFF_NEXT, v);
}
static inline uint32_t node_rightmost(const uint8_t *pg) {
    return cairn_get_u32(pg + INTERIOR_RIGHTMOST_OFF);
}
static inline void node_set_rightmost(uint8_t *pg, uint32_t v) {
    cairn_put_u32(pg + INTERIOR_RIGHTMOST_OFF, v);
}

static inline int node_is_leaf(const uint8_t *pg) {
    return node_type(pg) == CAIRN_PAGE_LEAF;
}
static inline size_t node_ptr_array_off(const uint8_t *pg) {
    return node_is_leaf(pg) ? LEAF_PTR_ARRAY_OFF : INTERIOR_PTR_ARRAY_OFF;
}
static inline uint16_t node_cell_ptr(const uint8_t *pg, int i) {
    return cairn_get_u16(pg + node_ptr_array_off(pg) + (size_t)i * 2);
}
static inline void node_set_cell_ptr(uint8_t *pg, int i, uint16_t off) {
    cairn_put_u16(pg + node_ptr_array_off(pg) + (size_t)i * 2, off);
}

void node_init(uint8_t *pg, uint8_t type, uint32_t page_size);
size_t node_free_space(const uint8_t *pg, uint32_t page_size);

cairn_rc node_get_leaf(const uint8_t *pg, uint32_t page_size, int i,
                       leaf_cell *out);
cairn_rc node_get_interior(const uint8_t *pg, uint32_t page_size, int i,
                           interior_cell *out);

/* Serialized size a cell would occupy (content bytes, excluding the pointer). */
size_t node_leaf_cell_size(uint32_t key_len, uint64_t val_len, bool inLine,
                           bool compressed, uint64_t stored_len);
size_t node_interior_cell_size(uint32_t key_len);

/* Insert/remove cells. Insert returns CAIRN_FULL when the page lacks room.
 * For a spilled value, `compressed`/`stored_len` describe the overflow chain. */
cairn_rc node_insert_leaf(uint8_t *pg, uint32_t page_size, int index,
                          const void *key, uint32_t key_len, const void *val,
                          uint64_t val_len, bool inLine, uint32_t overflow,
                          bool compressed, uint64_t stored_len);
cairn_rc node_insert_interior(uint8_t *pg, uint32_t page_size, int index,
                              const void *key, uint32_t key_len,
                              uint32_t child);
void node_delete(uint8_t *pg, uint32_t page_size, int index);

/* Binary search for `key`; sets *index to the first cell >= key and *found on
 * an exact match. Works for both node kinds. Returns CAIRN_CORRUPT if a cell
 * cannot be parsed. */
cairn_rc node_search(const uint8_t *pg, uint32_t page_size, const void *key,
                     uint32_t key_len, int *index, bool *found);

int cairn_key_cmp(const void *a, uint32_t alen, const void *b, uint32_t blen);

/* named.c: open a cursor over the named-database catalog tree. */
cairn_rc cairn_catalog_cursor(cairn_txn *txn, cairn_cursor **out);

/* Overwrite the child pointer of interior cell `i` in place. */
cairn_rc node_set_interior_child(uint8_t *pg, uint32_t page_size, int i,
                                 uint32_t child);

/* ------------------------------------------------------------------ */
/* txn.c - allocation, freelist, lifecycle                            */
/* ------------------------------------------------------------------ */

/* Allocate a page for this write txn (reused from the freelist or freshly
 * appended), returned pinned, dirty and zero-filled. */
cairn_rc cairn_txn_alloc(cairn_txn *txn, cairn_page **out);

/* Return a page to the freelist. */
cairn_rc cairn_txn_free(cairn_txn *txn, uint32_t pgno);

/* Pin a page for reading inside a txn (validated against the file size). */
cairn_rc cairn_txn_page(cairn_txn *txn, uint32_t pgno, cairn_page **out);

/* Grow txn->value_buf to at least `n` bytes. */
cairn_rc cairn_txn_reserve_value(cairn_txn *txn, size_t n);

/* Discard a write txn's uncommitted pages and restore the page count. */
void cairn_pager_rollback(cairn_pager *p, uint64_t page_count);

/* ------------------------------------------------------------------ */
/* btree.c                                                            */
/* ------------------------------------------------------------------ */

/* These operate on an explicit tree root so the same machinery serves both the
 * main database and named sub-databases. put may change the root (first insert
 * or a root split) and writes the new value back through `rootp`. */
cairn_rc cairn_btree_get(cairn_txn *txn, uint32_t root, const void *key,
                         uint32_t key_len, cairn_val *out);
cairn_rc cairn_btree_put(cairn_txn *txn, uint32_t *rootp, const void *key,
                         uint32_t key_len, const void *val, uint64_t val_len,
                         int flags);
cairn_rc cairn_btree_del(cairn_txn *txn, uint32_t *rootp, const void *key,
                         uint32_t key_len);

/* Materialize a leaf cell's value (inline, spilled, or compressed) into the
 * txn's value buffer. `cell` must reference a page that stays pinned for the
 * duration of the call. */
cairn_rc cairn_value_materialize(cairn_txn *txn, const leaf_cell *cell,
                                 cairn_val *out);

/* Overflow chains. */
cairn_rc cairn_overflow_write(cairn_txn *txn, const void *data, uint64_t len,
                              uint32_t *first_out);
cairn_rc cairn_overflow_read(cairn_txn *txn, uint32_t first, uint64_t len,
                             uint8_t *dst);
cairn_rc cairn_overflow_free(cairn_txn *txn, uint32_t first, uint64_t len);

/* Largest value stored inline; bigger values spill to overflow pages. */
static inline size_t cairn_inline_max(uint32_t page_size) {
    return (page_size - PAGE_HDR_SIZE) / 4;
}
static inline size_t cairn_overflow_capacity(uint32_t page_size) {
    return page_size - PAGE_HDR_SIZE;
}

/* ------------------------------------------------------------------ */
/* wal.c - write-ahead log                                            */
/* ------------------------------------------------------------------ */

#define CAIRN_WAL_VERSION 1u
#define CAIRN_WAL_HDR_SIZE 32u
#define CAIRN_WAL_FRAME_HDR 24u

enum {
    WAL_OFF_MAGIC = 0,
    WAL_OFF_VERSION = 8,
    WAL_OFF_PAGE_SIZE = 12,
    WAL_OFF_SALT = 16,
    WAL_OFF_FRAME_COUNT = 24,
    WAL_OFF_HDR_CRC = 28
};
enum {
    WFR_OFF_PGNO = 0,
    WFR_OFF_COMMIT = 4,
    WFR_OFF_SALT = 8,
    WFR_OFF_PAGE_CRC = 16,
    WFR_OFF_HDR_CRC = 20
};

/* Callback invoked for each committed page during replay. */
typedef cairn_rc (*cairn_wal_apply)(void *ctx, uint32_t pgno,
                                    const uint8_t *page, uint32_t page_size);

/* Parse a WAL image and replay its committed prefix through `apply`. This is
 * the entry point exercised by the wal fuzzer. */
cairn_rc cairn_wal_replay(const uint8_t *data, size_t len,
                          cairn_wal_apply apply, void *ctx);

/* Recover from <db>-wal into the main file, then remove the log. */
cairn_rc cairn_wal_recover_file(cairn_pager *p, const char *wal_path);

/* Minimal append-only writer used by tests and the checkpoint path. */
typedef struct cairn_wal_writer {
    int fd;
    uint32_t page_size;
    uint64_t salt;
    uint32_t frames;
} cairn_wal_writer;

cairn_rc cairn_wal_writer_open(cairn_wal_writer *w, const char *path,
                               uint32_t page_size, uint64_t salt);
cairn_rc cairn_wal_writer_frame(cairn_wal_writer *w, uint32_t pgno,
                                const uint8_t *page, int commit);
cairn_rc cairn_wal_writer_close(cairn_wal_writer *w);

#endif /* CAIRN_INTERNAL_H */
