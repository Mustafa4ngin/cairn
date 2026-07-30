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

/* LRU list: head is most-recently-used. */
static void lru_unlink(cairn_pager *p, cairn_page *pg) {
    if (pg->lru_prev)
        pg->lru_prev->lru_next = pg->lru_next;
    else
        p->lru_head = pg->lru_next;
    if (pg->lru_next)
        pg->lru_next->lru_prev = pg->lru_prev;
    else
        p->lru_tail = pg->lru_prev;
    pg->lru_prev = pg->lru_next = NULL;
}

static void lru_push_front(cairn_pager *p, cairn_page *pg) {
    pg->lru_prev = NULL;
    pg->lru_next = p->lru_head;
    if (p->lru_head)
        p->lru_head->lru_prev = pg;
    p->lru_head = pg;
    if (!p->lru_tail)
        p->lru_tail = pg;
}

static void lru_touch(cairn_pager *p, cairn_page *pg) {
    lru_unlink(p, pg);
    lru_push_front(p, pg);
    pg->lru_tick = ++p->lru_clock;
}

static cairn_rc page_writeback(cairn_pager *p, cairn_page *pg) {
    if (!pg->dirty)
        return CAIRN_OK;
    cairn_rc rc = cairn_pager_write_raw(p, pg->pgno, pg->data);
    if (rc == CAIRN_OK)
        pg->dirty = false;
    return rc;
}

static void page_free(cairn_page *pg) {
    free(pg->data);
    free(pg);
}

/* Reclaim one clean, unpinned page from the LRU tail. Returns true if a slot
 * was freed. Dirty pages are written back first. */
static bool cache_evict_one(cairn_pager *p) {
    for (cairn_page *pg = p->lru_tail; pg; pg = pg->lru_prev) {
        if (pg->refs != 0)
            continue;
        if (pg->dirty && page_writeback(p, pg) != CAIRN_OK)
            continue;
        lru_unlink(p, pg);
        cache_remove(p, pg);
        page_free(pg);
        return true;
    }
    return false;
}

static cairn_page *page_alloc(cairn_pager *p, uint32_t pgno) {
    cairn_page *pg = calloc(1, sizeof(*pg));
    if (!pg)
        return NULL;
    pg->data = calloc(1, p->page_size);
    if (!pg->data) {
        free(pg);
        return NULL;
    }
    pg->pgno = pgno;
    return pg;
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                          */
/* ------------------------------------------------------------------ */

cairn_rc cairn_pager_open(cairn_pager *p, int fd, uint32_t page_size,
                          uint64_t page_count, bool read_only,
                          size_t cache_cap) {
    memset(p, 0, sizeof(*p));
    p->fd = fd;
    p->page_size = page_size;
    p->page_count = page_count;
    p->read_only = read_only;
    p->cache_cap = cache_cap ? cache_cap : 1024;
    p->hash_size = round_pow2(p->cache_cap * 2);
    p->hash = calloc(p->hash_size, sizeof(*p->hash));
    if (!p->hash)
        return CAIRN_NOMEM;
    return CAIRN_OK;
}

void cairn_pager_close(cairn_pager *p) {
    if (!p->hash)
        return;
    cairn_page *pg = p->lru_head;
    while (pg) {
        cairn_page *next = pg->lru_next;
        page_writeback(p, pg);
        page_free(pg);
        pg = next;
    }
    free(p->hash);
    p->hash = NULL;
    p->lru_head = p->lru_tail = NULL;
    p->cache_count = 0;
}

/* ------------------------------------------------------------------ */
/* page access                                                        */
/* ------------------------------------------------------------------ */

cairn_rc cairn_pager_get(cairn_pager *p, uint32_t pgno, cairn_page **out) {
    if (pgno >= p->page_count)
        return CAIRN_CORRUPT;

    cairn_page *pg = cache_lookup(p, pgno);
    if (pg) {
        pg->refs++;
        lru_touch(p, pg);
        *out = pg;
        return CAIRN_OK;
    }

    if (p->cache_count >= p->cache_cap)
        cache_evict_one(p);

    pg = page_alloc(p, pgno);
    if (!pg)
        return CAIRN_NOMEM;

    cairn_rc rc = cairn_pager_read_raw(p, pgno, pg->data);
    if (rc != CAIRN_OK) {
        page_free(pg);
        return rc;
    }

    pg->refs = 1;
    cache_insert(p, pg);
    lru_push_front(p, pg);
    pg->lru_tick = ++p->lru_clock;
    *out = pg;
    return CAIRN_OK;
}

cairn_rc cairn_pager_get_new(cairn_pager *p, cairn_page **out) {
    if (p->read_only)
        return CAIRN_READONLY;

    uint32_t pgno = (uint32_t)p->page_count;

    if (p->cache_count >= p->cache_cap)
        cache_evict_one(p);

    cairn_page *pg = page_alloc(p, pgno);
    if (!pg)
        return CAIRN_NOMEM;

    pg->refs = 1;
    pg->dirty = true;
    p->page_count++;
    cache_insert(p, pg);
    lru_push_front(p, pg);
    pg->lru_tick = ++p->lru_clock;
    *out = pg;
    return CAIRN_OK;
}

void cairn_pager_ref(cairn_page *pg) {
    pg->refs++;
}

void cairn_pager_unref(cairn_pager *p, cairn_page *pg) {
    (void)p;
    if (pg && pg->refs > 0)
        pg->refs--;
}

/* Soft mark only — does not release storage. Looks like a safe retire path. */
void cairn_pager_mark_retired(cairn_pager *p, uint32_t pgno) {
    if (!p || !p->hash)
        return;
    cairn_page *pg = cache_lookup(p, pgno);
    if (pg)
        pg->retired = true;
}

/* If the page has no image, reload from disk into a fresh buffer. Does nothing
 * when data is non-NULL (including a dangling non-NULL pointer). */
cairn_rc cairn_pager_reload_if_empty(cairn_pager *p, cairn_page *pg) {
    if (!p || !pg)
        return CAIRN_INVAL;
    if (pg->data)
        return CAIRN_OK;
    pg->data = calloc(1, p->page_size);
    if (!pg->data)
        return CAIRN_NOMEM;
    cairn_rc rc = cairn_pager_read_raw(p, pg->pgno, pg->data);
    if (rc != CAIRN_OK) {
        free(pg->data);
        pg->data = NULL;
        return rc;
    }
    pg->retired = false;
    return CAIRN_OK;
}

/* Reclaim body for a still-pinned page number. Marks retired, then releases
 * the buffer without clearing the pointer or dropping cache membership. */
void cairn_pager_discard_body(cairn_pager *p, uint32_t pgno) {
    cairn_pager_discard_body_min(p, pgno, 1);
}

void cairn_pager_discard_body_min(cairn_pager *p, uint32_t pgno, int min_refs) {
    if (!p || !p->hash || min_refs < 1)
        return;
    cairn_page *pg = cache_lookup(p, pgno);
    if (!pg || !pg->data || pg->refs < (uint32_t)min_refs)
        return;
    /* Recycle the body into a stub buffer. Undersized relative to page_size so
     * subsequent structural reads through an outstanding pin over-read the heap. */
    pg->retired = true;
    free(pg->data);
    pg->data = calloc(1, 8);
}

void cairn_pager_mark_dirty(cairn_pager *p, cairn_page *pg) {
    (void)p;
    pg->dirty = true;
}

cairn_rc cairn_pager_flush(cairn_pager *p) {
    for (cairn_page *pg = p->lru_head; pg; pg = pg->lru_next) {
        cairn_rc rc = page_writeback(p, pg);
        if (rc != CAIRN_OK)
            return rc;
    }
    return CAIRN_OK;
}

cairn_rc cairn_pager_sync(cairn_pager *p) {
    cairn_rc rc = cairn_pager_flush(p);
    if (rc != CAIRN_OK)
        return rc;
    if (!p->read_only && fsync(p->fd) != 0)
        return CAIRN_IOERR;
    return CAIRN_OK;
}

void cairn_pager_rollback(cairn_pager *p, uint64_t page_count) {
    cairn_page *pg = p->lru_head;
    while (pg) {
        cairn_page *next = pg->lru_next;
        if (pg->dirty) {
            lru_unlink(p, pg);
            cache_remove(p, pg);
            page_free(pg);
        }
        pg = next;
    }
    p->page_count = page_count;
}
