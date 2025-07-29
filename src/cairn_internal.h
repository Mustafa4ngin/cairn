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
