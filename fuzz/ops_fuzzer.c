/*
 * ops_fuzzer: drive a fresh database with a byte-encoded command stream, so the
 * write path — insert, split, overflow spill, delete and freelist reuse — is
 * exercised with structured, stateful input. Small pages keep the tree deep.
 *
 * Stream grammar (all integers little-endian, truncated reads end the stream):
 *   op = u8
 *     op & 3 == 0: PUT  klen=u8 key[klen] vlen=u16 val[vlen]
 *     op & 3 == 1: GET  klen=u8 key[klen]
 *     op & 3 == 2: DEL  klen=u8 key[klen]
 *     op & 3 == 3: SCAN steps=u8   (cursor walk)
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
    cairn_db *db;
    /* NOWAL/NOSYNC keep each iteration fast; the WAL paths have their own
     * harness and tests. */
    int oflags = CAIRN_CREATE | CAIRN_EXCL | CAIRN_NOWAL | CAIRN_NOSYNC;
    if (cairn_open(path, oflags, &opts, &db) != CAIRN_OK)
        return 0;

    cairn_txn *txn;
    if (cairn_txn_begin(db, 0, &txn) != CAIRN_OK) {
        cairn_close(db);
        unlink(path);
        return 0;
    }

    reader r = {data, size, 0};
    uint8_t op;
    while (r_u8(&r, &op)) {
        uint8_t klen;
        const uint8_t *key;
        switch (op & 3) {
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
            cairn_val k = {key, klen}, out;
            cairn_get(txn, k, &out);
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
        default: { /* SCAN */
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
        }
    }

out:
    cairn_txn_commit(txn);
    cairn_close(db);
    unlink(path);
    return 0;
}
