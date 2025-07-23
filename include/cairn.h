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
