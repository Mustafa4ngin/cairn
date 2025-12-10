/*
 * Write-ahead log. A WAL file is a small header followed by a sequence of
 * frames, each carrying one full page image. Frames are validated by a shared
 * salt plus per-frame and per-page CRCs; only the prefix ending at the last
 * frame flagged "commit" is durable and gets replayed. Everything after an
 * incomplete or corrupt frame is discarded, which is how a crash mid-commit is
 * undone on the next open.
 */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* replay                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    size_t image_off;   /* byte offset of the page image within the buffer */
    uint32_t pgno;
    int commit;
} wal_frame;

cairn_rc cairn_wal_replay(const uint8_t *data, size_t len,
                          cairn_wal_apply apply, void *ctx) {
    if (len < CAIRN_WAL_HDR_SIZE)
        return CAIRN_CORRUPT;
    if (memcmp(data + WAL_OFF_MAGIC, CAIRN_WAL_MAGIC, CAIRN_WAL_MAGIC_LEN) != 0)
        return CAIRN_CORRUPT;

    uint32_t hdr_crc = cairn_get_u32(data + WAL_OFF_HDR_CRC);
    if (cairn_crc32(0, data, WAL_OFF_HDR_CRC) != hdr_crc)
        return CAIRN_CORRUPT;

    uint32_t version = cairn_get_u32(data + WAL_OFF_VERSION);
    if (version != CAIRN_WAL_VERSION)
        return CAIRN_VERSION;

    uint32_t page_size = cairn_get_u32(data + WAL_OFF_PAGE_SIZE);
    if (page_size < CAIRN_PAGE_MIN || page_size > CAIRN_PAGE_MAX ||
        (page_size & (page_size - 1)) != 0)
        return CAIRN_CORRUPT;

    uint64_t salt = cairn_get_u64(data + WAL_OFF_SALT);

    size_t frame_size = CAIRN_WAL_FRAME_HDR + page_size;
    size_t cap = 16, nframes = 0;
    wal_frame *frames = malloc(cap * sizeof(*frames));
    if (!frames)
        return CAIRN_NOMEM;

    size_t pos = CAIRN_WAL_HDR_SIZE;
    long last_commit = -1;

    while (pos + frame_size <= len) {
        const uint8_t *fh = data + pos;
        uint32_t pgno = cairn_get_u32(fh + WFR_OFF_PGNO);
        uint32_t commit = cairn_get_u32(fh + WFR_OFF_COMMIT);
        uint64_t fsalt = cairn_get_u64(fh + WFR_OFF_SALT);
        uint32_t page_crc = cairn_get_u32(fh + WFR_OFF_PAGE_CRC);
        uint32_t fhdr_crc = cairn_get_u32(fh + WFR_OFF_HDR_CRC);

        if (cairn_crc32(0, fh, WFR_OFF_HDR_CRC) != fhdr_crc)
            break; /* torn frame header: stop here */
        if (fsalt != salt)
            break; /* belongs to a previous WAL generation */

        const uint8_t *image = fh + CAIRN_WAL_FRAME_HDR;
        if (cairn_crc32(0, image, page_size) != page_crc)
            break; /* torn page image */

        if (nframes == cap) {
            cap *= 2;
            wal_frame *nf = realloc(frames, cap * sizeof(*frames));
            if (!nf) {
                free(frames);
                return CAIRN_NOMEM;
            }
            frames = nf;
        }
        frames[nframes].image_off = pos + CAIRN_WAL_FRAME_HDR;
        frames[nframes].pgno = pgno;
        frames[nframes].commit = commit != 0;
        if (commit)
            last_commit = (long)nframes;
        nframes++;
        pos += frame_size;
    }

    cairn_rc rc = CAIRN_OK;
    if (apply && last_commit >= 0) {
        for (long i = 0; i <= last_commit; i++) {
            rc = apply(ctx, frames[i].pgno, data + frames[i].image_off,
                       page_size);
            if (rc != CAIRN_OK)
                break;
        }
    }
    free(frames);
    return rc;
}

/* ------------------------------------------------------------------ */
/* file recovery                                                      */
/* ------------------------------------------------------------------ */

static cairn_rc apply_to_pager(void *ctx, uint32_t pgno, const uint8_t *page,
                               uint32_t page_size) {
    cairn_pager *p = ctx;
    if (page_size != p->page_size)
        return CAIRN_CORRUPT;
    if (pgno >= p->page_count)
        p->page_count = pgno + 1; /* WAL may extend the file */
    return cairn_pager_write_raw(p, pgno, page);
}

cairn_rc cairn_wal_recover_file(cairn_pager *p, const char *wal_path) {
    int fd = open(wal_path, O_RDONLY);
    if (fd < 0)
        return CAIRN_OK; /* no log -> nothing to do */

    off_t size = lseek(fd, 0, SEEK_END);
    if (size <= 0) {
        close(fd);
        unlink(wal_path);
        return CAIRN_OK;
    }
    uint8_t *buf = malloc((size_t)size);
    if (!buf) {
        close(fd);
        return CAIRN_NOMEM;
    }
    size_t got = 0;
    while (got < (size_t)size) {
        ssize_t n = pread(fd, buf + got, (size_t)size - got, (off_t)got);
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    close(fd);

    cairn_rc rc = cairn_wal_replay(buf, got, apply_to_pager, p);
    free(buf);
    if (rc == CAIRN_OK) {
        fsync(p->fd);
        unlink(wal_path);
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* writer                                                             */
/* ------------------------------------------------------------------ */

static cairn_rc write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = buf;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n < 0)
            return CAIRN_IOERR;
        p += n;
        len -= (size_t)n;
    }
    return CAIRN_OK;
}

cairn_rc cairn_wal_writer_open(cairn_wal_writer *w, const char *path,
                               uint32_t page_size, uint64_t salt) {
    w->fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (w->fd < 0)
        return CAIRN_IOERR;
    w->page_size = page_size;
    w->salt = salt;
    w->frames = 0;

    uint8_t hdr[CAIRN_WAL_HDR_SIZE];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr + WAL_OFF_MAGIC, CAIRN_WAL_MAGIC, CAIRN_WAL_MAGIC_LEN);
    cairn_put_u32(hdr + WAL_OFF_VERSION, CAIRN_WAL_VERSION);
    cairn_put_u32(hdr + WAL_OFF_PAGE_SIZE, page_size);
    cairn_put_u64(hdr + WAL_OFF_SALT, salt);
    cairn_put_u32(hdr + WAL_OFF_FRAME_COUNT, 0);
    cairn_put_u32(hdr + WAL_OFF_HDR_CRC, cairn_crc32(0, hdr, WAL_OFF_HDR_CRC));
    return write_all(w->fd, hdr, sizeof(hdr));
}

cairn_rc cairn_wal_writer_frame(cairn_wal_writer *w, uint32_t pgno,
                                const uint8_t *page, int commit) {
    uint8_t fh[CAIRN_WAL_FRAME_HDR];
    memset(fh, 0, sizeof(fh));
    cairn_put_u32(fh + WFR_OFF_PGNO, pgno);
    cairn_put_u32(fh + WFR_OFF_COMMIT, commit ? 1u : 0u);
    cairn_put_u64(fh + WFR_OFF_SALT, w->salt);
    cairn_put_u32(fh + WFR_OFF_PAGE_CRC, cairn_crc32(0, page, w->page_size));
    cairn_put_u32(fh + WFR_OFF_HDR_CRC, cairn_crc32(0, fh, WFR_OFF_HDR_CRC));
    cairn_rc rc = write_all(w->fd, fh, sizeof(fh));
    if (rc != CAIRN_OK)
        return rc;
    rc = write_all(w->fd, page, w->page_size);
    if (rc == CAIRN_OK)
        w->frames++;
    return rc;
}

cairn_rc cairn_wal_writer_close(cairn_wal_writer *w) {
    if (w->fd < 0)
        return CAIRN_OK;
    fsync(w->fd);
    int rc = close(w->fd);
    w->fd = -1;
    return rc == 0 ? CAIRN_OK : CAIRN_IOERR;
}
