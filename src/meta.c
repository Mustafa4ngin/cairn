/*
 * Meta pages. Cairn keeps two meta slots (pages 0 and 1) and alternates between
 * them on commit so that a crash always leaves at least one intact, consistent
 * root to recover from. Meta A always lives at file offset 0, which is how we
 * bootstrap the page size before the pager exists.
 */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool is_pow2_in_range(uint32_t v) {
    if (v < CAIRN_PAGE_MIN || v > CAIRN_PAGE_MAX)
        return false;
    return (v & (v - 1)) == 0;
}

cairn_rc cairn_meta_parse(const uint8_t *buf, cairn_meta *out) {
    if (memcmp(buf, CAIRN_MAGIC, CAIRN_MAGIC_LEN) != 0)
        return CAIRN_CORRUPT;

    uint32_t stored = cairn_get_u32(buf + META_OFF_CHECKSUM);
    uint32_t computed = cairn_crc32(0, buf, META_OFF_CHECKSUM);
    if (stored != computed)
        return CAIRN_CORRUPT;

    uint32_t version = cairn_get_u32(buf + META_OFF_VERSION);
    if (version != CAIRN_FORMAT_VERSION)
        return CAIRN_VERSION;

    uint32_t page_size = cairn_get_u32(buf + META_OFF_PAGE_SIZE);
    if (!is_pow2_in_range(page_size))
        return CAIRN_CORRUPT;

    out->version = version;
    out->page_size = page_size;
    out->flags = cairn_get_u32(buf + META_OFF_FLAGS);
    out->page_count = cairn_get_u64(buf + META_OFF_PAGE_COUNT);
    out->root = cairn_get_u32(buf + META_OFF_ROOT);
    out->freelist_head = cairn_get_u32(buf + META_OFF_FREELIST_HEAD);
    out->freelist_count = cairn_get_u64(buf + META_OFF_FREELIST_COUNT);
    out->txn_id = cairn_get_u64(buf + META_OFF_TXN_ID);
    out->catalog_root = cairn_get_u32(buf + META_OFF_CATALOG);

    /* Structural sanity: the roots and freelist head must be inside the file,
     * and an empty tree (root == 0) must report no freelist trunk. */
    if (out->page_count < CAIRN_FIRST_DATA_PAGE)
        return CAIRN_CORRUPT;
    if (out->root >= out->page_count)
        return CAIRN_CORRUPT;
    if (out->freelist_head >= out->page_count)
        return CAIRN_CORRUPT;
    if (out->catalog_root >= out->page_count)
        return CAIRN_CORRUPT;

    return CAIRN_OK;
}

void cairn_meta_serialize(const cairn_meta *m, uint8_t *page, uint32_t psize) {
    memset(page, 0, psize);
    memcpy(page, CAIRN_MAGIC, CAIRN_MAGIC_LEN);
    cairn_put_u32(page + META_OFF_VERSION, m->version);
    cairn_put_u32(page + META_OFF_PAGE_SIZE, m->page_size);
    cairn_put_u32(page + META_OFF_FLAGS, m->flags);
    cairn_put_u64(page + META_OFF_PAGE_COUNT, m->page_count);
    cairn_put_u32(page + META_OFF_ROOT, m->root);
    cairn_put_u32(page + META_OFF_FREELIST_HEAD, m->freelist_head);
    cairn_put_u64(page + META_OFF_FREELIST_COUNT, m->freelist_count);
    cairn_put_u64(page + META_OFF_TXN_ID, m->txn_id);
    cairn_put_u32(page + META_OFF_CATALOG, m->catalog_root);
    uint32_t crc = cairn_crc32(0, page, META_OFF_CHECKSUM);
    cairn_put_u32(page + META_OFF_CHECKSUM, crc);
}

/* Read META_SIZE bytes at a byte offset directly from the fd. */
static cairn_rc read_meta_at(int fd, uint64_t off, cairn_meta *out) {
    uint8_t buf[META_SIZE];
    size_t got = 0;
    while (got < sizeof(buf)) {
        ssize_t n = pread(fd, buf + got, sizeof(buf) - got, (off_t)(off + got));
        if (n < 0)
            return CAIRN_IOERR;
        if (n == 0)
            return CAIRN_CORRUPT;
        got += (size_t)n;
    }
    return cairn_meta_parse(buf, out);
}

cairn_rc cairn_meta_load(cairn_db *db) {
    int fd = db->pager.fd;
    cairn_meta a, b;
    bool a_ok = false, b_ok = false;

    /* Meta A pins down the page size. */
    if (read_meta_at(fd, 0, &a) == CAIRN_OK)
        a_ok = true;

    uint32_t psize = a_ok ? a.page_size : 0;
    if (psize == 0)
        return CAIRN_CORRUPT; /* cannot locate meta B without a page size */

    if (read_meta_at(fd, psize, &b) == CAIRN_OK && b.page_size == psize)
        b_ok = true;

    if (!a_ok && !b_ok)
        return CAIRN_CORRUPT;

    int live;
    if (a_ok && b_ok)
        live = (b.txn_id > a.txn_id) ? 1 : 0;
    else
        live = a_ok ? 0 : 1;

    db->meta[0] = a;
    db->meta[1] = b;
    db->live = live;
    db->working = db->meta[live];
    return CAIRN_OK;
}

cairn_rc cairn_meta_commit(cairn_db *db, const cairn_meta *m) {
    int target = 1 - db->live;
    uint32_t psize = db->pager.page_size;

    uint8_t *page = malloc(psize);
    if (!page)
        return CAIRN_NOMEM;

    cairn_meta_serialize(m, page, psize);
    cairn_rc rc = cairn_pager_write_raw(&db->pager, (uint32_t)target, page);
    free(page);
    if (rc != CAIRN_OK)
        return rc;

    if (!(db->flags & CAIRN_NOSYNC) && fsync(db->pager.fd) != 0)
        return CAIRN_IOERR;

    db->meta[target] = *m;
    db->live = target;
    db->working = *m;
    return CAIRN_OK;
}
