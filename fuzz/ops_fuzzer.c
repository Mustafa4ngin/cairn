/*
 * ops_fuzzer: drive a fresh database with a byte-encoded command stream, so the
 * write path — insert, split, overflow spill, delete, freelist reuse, and
 * cursor/txn lifecycle — is exercised with structured, stateful input. Small
 * pages and a small page cache keep the tree deep and force cache turnover.
 *
 * Stream grammar (all integers little-endian, truncated reads end the stream):
 *   op = u8
 *     op & 7 == 0: PUT       klen=u8 key[klen] vlen=u16 val[vlen]
 *     op & 7 == 1: GET       klen=u8 key[klen]
 *     op & 7 == 2: DEL       klen=u8 key[klen]
 *     op & 7 == 3: SCAN      steps=u8   (open, walk, close)
 *     op & 7 == 4: CUR_OPEN            (open held cursor + first)
 *     op & 7 == 5: CUR_NEXT  steps=u8
 *     op & 7 == 6: GET_HOLD  klen=u8 key[klen]  (keep value pointer)
 *     op & 7 == 7: LIFECYCLE kind=u8
 *                  kind&3==0: CUR_CLOSE
 *                  kind&3==1: ABORT (ends stream)
 *                  kind&3==2: TOUCH_HOLD (read held value bytes)
 *                  kind&3==3: NAMED_DROP name_len=u8 name[...]
 */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    const uint8_t *p;
    size_t n;
    size_t i;
} reader;

static int r_u8(reader *r, uint8_t *out) {
    if (r->i >= r->n)
        return 0;
    *out = r->p[r->i++];
    return 1;
}
static int r_u16(reader *r, uint16_t *out) {
    if (r->i + 2 > r->n)
        return 0;
    *out = (uint16_t)(r->p[r->i] | (r->p[r->i + 1] << 8));
    r->i += 2;
    return 1;
}
static int r_bytes(reader *r, size_t len, const uint8_t **out) {
    if (r->i + len > r->n)
        return 0;
    *out = r->p + r->i;
    r->i += len;
    return 1;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0 || size > (4u << 20))
        return 0;

    char path[64];
    strcpy(path, "/tmp/cairn-ops-XXXXXX");
    int fd = mkstemp(path);
    if (fd < 0)
        return 0;
    close(fd);
    unlink(path);

    cairn_options opts = {0};
    opts.page_size = 512;
    opts.cache_pages = 16;
    cairn_db *db;
    int oflags = CAIRN_CREATE | CAIRN_EXCL | CAIRN_NOWAL | CAIRN_NOSYNC;
    if (cairn_open(path, oflags, &opts, &db) != CAIRN_OK)
        return 0;

    cairn_txn *txn;
    if (cairn_txn_begin(db, 0, &txn) != CAIRN_OK) {
        cairn_close(db);
        unlink(path);
        return 0;
    }

    cairn_cursor *held = NULL;
    const void *held_data = NULL;
    size_t held_size = 0;
    int aborted = 0;

    reader r = {data, size, 0};
    uint8_t op;
    while (r_u8(&r, &op)) {
        uint8_t klen;
        const uint8_t *key;
        switch (op & 7) {
        case 0: { /* PUT */
            uint16_t vlen;
            const uint8_t *val;
            if (!r_u8(&r, &klen) || !r_bytes(&r, klen, &key))
                goto out;
            if (!r_u16(&r, &vlen) || !r_bytes(&r, vlen, &val))
                goto out;
            if (klen == 0)
                break;
            cairn_val k = {key, klen}, v = {val, vlen};
            cairn_put(txn, k, v, 0);
            break;
        }
        case 1: { /* GET */
            if (!r_u8(&r, &klen) || !r_bytes(&r, klen, &key))
                goto out;
            if (klen == 0)
                break;
            cairn_val k = {key, klen}, outv;
            cairn_get(txn, k, &outv);
            break;
        }
        case 2: { /* DEL */
            if (!r_u8(&r, &klen) || !r_bytes(&r, klen, &key))
                goto out;
            if (klen == 0)
                break;
            cairn_val k = {key, klen};
            cairn_del(txn, k);
            break;
        }
        case 3: { /* SCAN open/walk/close */
            uint8_t steps;
            if (!r_u8(&r, &steps))
                goto out;
            cairn_cursor *cur;
            if (cairn_cursor_open(txn, &cur) == CAIRN_OK) {
                cairn_val k, v;
                cairn_rc rc = cairn_cursor_first(cur, &k, &v);
                while (rc == CAIRN_OK && steps-- > 0)
                    rc = cairn_cursor_next(cur, &k, &v);
                cairn_cursor_close(cur);
            }
            break;
        }
        case 4: { /* CUR_OPEN: hold a live cursor */
            if (held) {
                cairn_cursor_close(held);
                held = NULL;
            }
            if (cairn_cursor_open(txn, &held) == CAIRN_OK) {
                cairn_val k, v;
                if (cairn_cursor_first(held, &k, &v) != CAIRN_OK) {
                    cairn_cursor_close(held);
                    held = NULL;
                }
            }
            break;
        }
        case 5: { /* CUR_NEXT on held cursor */
            uint8_t steps;
            if (!r_u8(&r, &steps))
                goto out;
            if (!held)
                break;
            cairn_val k, v;
            cairn_rc rc = CAIRN_OK;
            while (rc == CAIRN_OK && steps-- > 0)
                rc = cairn_cursor_next(held, &k, &v);
            break;
        }
        case 6: { /* GET_HOLD: retain value pointer across later ops */
            if (!r_u8(&r, &klen) || !r_bytes(&r, klen, &key))
                goto out;
            if (klen == 0)
                break;
            cairn_val k = {key, klen}, outv;
            if (cairn_get(txn, k, &outv) == CAIRN_OK && outv.size > 0) {
                held_data = outv.data;
                held_size = outv.size;
            }
            break;
        }
        default: { /* LIFECYCLE */
            uint8_t kind;
            if (!r_u8(&r, &kind))
                goto out;
            switch (kind & 3) {
            case 0: /* CUR_CLOSE */
                if (held) {
                    cairn_cursor_close(held);
                    held = NULL;
                }
                break;
            case 1: /* ABORT: cursors still linked; rollback runs first */
                held = NULL;
                cairn_txn_abort(txn);
                txn = NULL;
                aborted = 1;
                goto out;
            case 2: { /* TOUCH_HOLD */
                volatile uint8_t acc = 0;
                if (held_data && held_size) {
                    const uint8_t *b = (const uint8_t *)held_data;
                    for (size_t i = 0; i < held_size; i++)
                        acc ^= b[i];
                }
                (void)acc;
                break;
            }
            default: { /* NAMED_DROP: seed a named db, open a cursor, drop it */
                uint8_t nlen;
                const uint8_t *nm;
                if (!r_u8(&r, &nlen) || nlen == 0 || nlen > 64)
                    break;
                if (!r_bytes(&r, nlen, &nm))
                    goto out;
                char name[65];
                memcpy(name, nm, nlen);
                name[nlen] = 0;
                cairn_dbi *h = NULL;
                if (cairn_dbi_open(txn, name, CAIRN_CREATE, &h) == CAIRN_OK) {
                    for (int i = 0; i < 8; i++) {
                        char nk[4] = {'k', (char)('0' + i), 0};
                        cairn_val kk = {nk, 2}, vv = {"named-val-pad-xxxxxxxx", 20};
                        cairn_dbi_put(h, kk, vv, 0);
                    }
                    cairn_cursor *sc = NULL;
                    if (cairn_dbi_cursor(h, &sc) == CAIRN_OK) {
                        cairn_val a, b;
                        cairn_cursor_first(sc, &a, &b);
                        cairn_dbi_close(h);
                        h = NULL;
                        cairn_dbi_drop(txn, name);
                        if (held)
                            cairn_cursor_close(held);
                        held = sc;
                    }
                    if (h)
                        cairn_dbi_close(h);
                }
                break;
            }
            }
            break;
        }
        }
    }

out:
    if (held)
        cairn_cursor_close(held);
    if (txn && !aborted)
        cairn_txn_commit(txn);
    else if (txn && aborted) {
        /* already aborted */
    }
    cairn_close(db);
    unlink(path);
    return 0;
}
