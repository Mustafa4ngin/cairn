/*
 * Archive dump/restore. The replay parser is the security-relevant part: it
 * walks an untrusted byte stream and must never read past the buffer. The dump
 * and load helpers build on it and on the public API plus the internal catalog
 * cursor.
 */
#define _POSIX_C_SOURCE 200809L
#include "cairn_archive.h"

#include "cairn_internal.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const uint8_t AR_MAGIC[8] = {'C', 'A', 'I', 'R', 'N', 'A', 'R', '1'};

cairn_rc cairn_archive_replay(const void *data, size_t len, cairn_ar_cb cb,
                              void *ctx) {
    const uint8_t *p = data;
    const uint8_t *end = p + len;
    if (len < sizeof(AR_MAGIC) || memcmp(p, AR_MAGIC, sizeof(AR_MAGIC)) != 0)
        return CAIRN_CORRUPT;
    p += sizeof(AR_MAGIC);

    for (;;) {
        if (p >= end)
            return CAIRN_CORRUPT; /* missing END frame */
        uint8_t kind = *p++;
        cairn_ar_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = kind;

        if (kind == CAIRN_AR_END)
            return CAIRN_OK;

        if (kind == CAIRN_AR_MAIN) {
            /* no payload */
        } else if (kind == CAIRN_AR_NAMED) {
            if ((size_t)(end - p) < 2)
                return CAIRN_CORRUPT;
            uint32_t nl = cairn_get_u16(p);
            p += 2;
            if ((uint32_t)(end - p) < nl)
                return CAIRN_CORRUPT;
            ev.name = p;
            ev.namelen = nl;
            p += nl;
        } else if (kind == CAIRN_AR_ENTRY) {
            if ((size_t)(end - p) < 4)
                return CAIRN_CORRUPT;
            uint32_t kl = cairn_get_u32(p);
            p += 4;
            if ((uint32_t)(end - p) < kl)
                return CAIRN_CORRUPT;
            ev.key = p;
            ev.klen = kl;
            p += kl;
            if ((size_t)(end - p) < 4)
                return CAIRN_CORRUPT;
            uint32_t vl = cairn_get_u32(p);
            p += 4;
            if ((uint32_t)(end - p) < vl)
                return CAIRN_CORRUPT;
            ev.val = p;
            ev.vlen = vl;
            p += vl;
        } else {
            return CAIRN_CORRUPT; /* unknown frame kind */
        }

        if (cb) {
            cairn_rc rc = cb(ctx, &ev);
            if (rc != CAIRN_OK)
                return rc;
        }
    }
}

/* ------------------------------------------------------------------ */
/* dump                                                               */
/* ------------------------------------------------------------------ */

static cairn_rc wr(int fd, const void *b, size_t n) {
    const uint8_t *p = b;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0)
            return CAIRN_IOERR;
        p += w;
        n -= (size_t)w;
