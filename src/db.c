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
