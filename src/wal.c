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
