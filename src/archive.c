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
    }
    return CAIRN_OK;
}

static cairn_rc wr_entry(int fd, cairn_val k, cairn_val v) {
    uint8_t hdr[9];
    hdr[0] = CAIRN_AR_ENTRY;
    cairn_put_u32(hdr + 1, (uint32_t)k.size);
    cairn_rc rc = wr(fd, hdr, 5);
    if (rc == CAIRN_OK)
        rc = wr(fd, k.data, k.size);
    if (rc != CAIRN_OK)
        return rc;
    uint8_t vl[4];
    cairn_put_u32(vl, (uint32_t)v.size);
    rc = wr(fd, vl, 4);
    if (rc == CAIRN_OK)
        rc = wr(fd, v.data, v.size);
    return rc;
}

static cairn_rc dump_cursor(int fd, cairn_cursor *cur) {
    cairn_val k, v;
    cairn_rc rc = cairn_cursor_first(cur, &k, &v);
    while (rc == CAIRN_OK) {
        cairn_rc wrc = wr_entry(fd, k, v);
        if (wrc != CAIRN_OK)
            return wrc;
        rc = cairn_cursor_next(cur, &k, &v);
    }
    return (rc == CAIRN_NOTFOUND) ? CAIRN_OK : rc;
}

cairn_rc cairn_archive_dump(cairn_db *db, const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return CAIRN_IOERR;

    cairn_txn *t = NULL;
    cairn_cursor *c = NULL;
    cairn_rc rc = wr(fd, AR_MAGIC, sizeof(AR_MAGIC));
    if (rc != CAIRN_OK)
        goto out;
    if ((rc = cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t)) != CAIRN_OK)
        goto out;

    uint8_t main_tag = CAIRN_AR_MAIN;
    if ((rc = wr(fd, &main_tag, 1)) != CAIRN_OK)
        goto out;
    if ((rc = cairn_cursor_open(t, &c)) != CAIRN_OK)
        goto out;
    rc = dump_cursor(fd, c);
    cairn_cursor_close(c);
    c = NULL;
    if (rc != CAIRN_OK)
        goto out;

    cairn_cursor *cat;
    if (cairn_catalog_cursor(t, &cat) == CAIRN_OK) {
        cairn_val name, desc;
        for (cairn_rc cr = cairn_cursor_first(cat, &name, &desc);
             cr == CAIRN_OK; cr = cairn_cursor_next(cat, &name, &desc)) {
            if (name.size == 0 || name.size > 65535)
                continue;
            char nm[256];
            if (name.size >= sizeof(nm))
                continue;
            memcpy(nm, name.data, name.size);
            nm[name.size] = 0;

            uint8_t hdr[3];
            hdr[0] = CAIRN_AR_NAMED;
            cairn_put_u16(hdr + 1, (uint16_t)name.size);
            if ((rc = wr(fd, hdr, 3)) != CAIRN_OK ||
                (rc = wr(fd, name.data, name.size)) != CAIRN_OK)
                break;

            cairn_dbi *h;
            if (cairn_dbi_open(t, nm, 0, &h) != CAIRN_OK)
                continue;
            cairn_cursor *sc;
            if (cairn_dbi_cursor(h, &sc) == CAIRN_OK) {
                rc = dump_cursor(fd, sc);
                cairn_cursor_close(sc);
            }
            cairn_dbi_close(h);
            if (rc != CAIRN_OK)
                break;
        }
        cairn_cursor_close(cat);
    }

    if (rc == CAIRN_OK) {
        uint8_t endtag = CAIRN_AR_END;
        rc = wr(fd, &endtag, 1);
    }

out:
    if (c)
        cairn_cursor_close(c);
    if (t)
        cairn_txn_commit(t);
    close(fd);
    return rc;
}

/* ------------------------------------------------------------------ */
/* load                                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    cairn_txn *txn;
    cairn_dbi *current; /* NULL means the main database */
} load_ctx;

static cairn_rc load_cb(void *vctx, const cairn_ar_event *ev) {
    load_ctx *c = vctx;
    if (ev->kind == CAIRN_AR_MAIN) {
        if (c->current) {
            cairn_dbi_close(c->current);
            c->current = NULL;
        }
    } else if (ev->kind == CAIRN_AR_NAMED) {
        if (c->current)
            cairn_dbi_close(c->current);
        c->current = NULL;
        if (ev->namelen >= 256)
            return CAIRN_INVAL;
        char nm[256];
        memcpy(nm, ev->name, ev->namelen);
        nm[ev->namelen] = 0;
        return cairn_dbi_open(c->txn, nm, CAIRN_CREATE, &c->current);
    } else if (ev->kind == CAIRN_AR_ENTRY) {
        cairn_val k = {ev->key, ev->klen}, v = {ev->val, ev->vlen};
        if (ev->klen == 0)
            return CAIRN_OK;
        if (c->current)
            return cairn_dbi_put(c->current, k, v, 0);
        return cairn_put(c->txn, k, v, 0);
    }
    return CAIRN_OK;
}

cairn_rc cairn_archive_load(cairn_db *db, const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return CAIRN_IOERR;
    off_t sz = lseek(fd, 0, SEEK_END);
    if (sz < 0) {
        close(fd);
        return CAIRN_IOERR;
    }
    uint8_t *buf = malloc((size_t)sz);
    if (!buf) {
        close(fd);
        return CAIRN_NOMEM;
    }
    size_t got = 0;
    while (got < (size_t)sz) {
        ssize_t n = pread(fd, buf + got, (size_t)sz - got, (off_t)got);
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    close(fd);

    cairn_txn *t;
    cairn_rc rc = cairn_txn_begin(db, 0, &t);
    if (rc != CAIRN_OK) {
        free(buf);
        return rc;
    }
    load_ctx ctx = {t, NULL};
    rc = cairn_archive_replay(buf, got, load_cb, &ctx);
    if (ctx.current)
        cairn_dbi_close(ctx.current);
    free(buf);

    if (rc == CAIRN_OK)
        rc = cairn_txn_commit(t);
    else
        cairn_txn_abort(t);
    return rc;
}
