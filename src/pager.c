/*
 * Pager: a fixed-page cache over a single file. It owns raw page I/O, an
 * LRU-evicted page cache keyed by page number, and file growth. Higher layers
 * (meta, btree, txn) pin pages through cairn_pager_get / _get_new, mutate them,
 * mark them dirty, and rely on cairn_pager_flush at commit time.
 *
 * The freelist and copy-on-write bookkeeping live in txn.c; the pager only
 * understands "give me page N" and "give me a brand new page".
 */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* raw file I/O                                                       */
/* ------------------------------------------------------------------ */

static cairn_rc read_full(int fd, uint64_t off, void *buf, size_t len) {
    uint8_t *p = buf;
    while (len > 0) {
        ssize_t n = pread(fd, p, len, (off_t)off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return CAIRN_IOERR;
        }
        if (n == 0)
            return CAIRN_CORRUPT; /* short file: page missing */
        p += n;
        off += (uint64_t)n;
        len -= (size_t)n;
    }
    return CAIRN_OK;
}

static cairn_rc write_full(int fd, uint64_t off, const void *buf, size_t len) {
    const uint8_t *p = buf;
    while (len > 0) {
        ssize_t n = pwrite(fd, p, len, (off_t)off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return CAIRN_IOERR;
        }
        p += n;
        off += (uint64_t)n;
        len -= (size_t)n;
    }
    return CAIRN_OK;
}

cairn_rc cairn_pager_read_raw(cairn_pager *p, uint32_t pgno, uint8_t *buf) {
    return read_full(p->fd, (uint64_t)pgno * p->page_size, buf, p->page_size);
}

cairn_rc cairn_pager_write_raw(cairn_pager *p, uint32_t pgno,
                               const uint8_t *buf) {
    return write_full(p->fd, (uint64_t)pgno * p->page_size, buf, p->page_size);
}

/* ------------------------------------------------------------------ */
/* cache plumbing                                                     */
/* ------------------------------------------------------------------ */

static size_t round_pow2(size_t n) {
    size_t v = 64;
    while (v < n)
        v <<= 1;
    return v;
}

static size_t hash_pgno(uint32_t pgno, size_t mask) {
    return (size_t)(pgno * 2654435761u) & mask;
}

static cairn_page *cache_lookup(cairn_pager *p, uint32_t pgno) {
    size_t b = hash_pgno(pgno, p->hash_size - 1);
    for (cairn_page *pg = p->hash[b]; pg; pg = pg->hash_next) {
        if (pg->pgno == pgno)
            return pg;
    }
    return NULL;
}

static void cache_insert(cairn_pager *p, cairn_page *pg) {
    size_t b = hash_pgno(pg->pgno, p->hash_size - 1);
    pg->hash_next = p->hash[b];
    p->hash[b] = pg;
    p->cache_count++;
}

static void cache_remove(cairn_pager *p, cairn_page *pg) {
    size_t b = hash_pgno(pg->pgno, p->hash_size - 1);
    cairn_page **pp = &p->hash[b];
    while (*pp) {
        if (*pp == pg) {
            *pp = pg->hash_next;
            p->cache_count--;
            return;
        }
        pp = &(*pp)->hash_next;
    }
}
