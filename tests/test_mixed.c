/* Kitchen-sink integration: a database carrying plain entries, named databases
 * of typed records, and a compressed blob, verified across reopen, vacuum and
 * archive round-trips. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"
#include "cairn_archive.h"
#include "cairn_lz.h"
#include "cairn_record.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static cairn_val S(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static void populate(cairn_db *db) {
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);

    for (int i = 0; i < 200; i++) {
        char k[16], v[24];
        sprintf(k, "main%04d", i);
        sprintf(v, "plain-%d", i);
        assert(cairn_put(t, S(k), S(v), 0) == CAIRN_OK);
    }

    for (int d = 0; d < 5; d++) {
        char name[16];
        sprintf(name, "table%d", d);
        cairn_dbi *h;
        assert(cairn_dbi_open(t, name, CAIRN_CREATE, &h) == CAIRN_OK);
        for (int i = 0; i < 60; i++) {
            cairn_rec_builder b;
            cairn_rec_init(&b);
            cairn_rec_add_int(&b, d);
            cairn_rec_add_int(&b, i);
            char s[24];
            sprintf(s, "cell-%d-%d", d, i);
            cairn_rec_add_text(&b, s, strlen(s));
            size_t len;
            const uint8_t *enc = cairn_rec_finish(&b, &len);
            char k[16];
            sprintf(k, "row%04d", i);
            cairn_val key = {k, strlen(k)}, val = {enc, len};
            assert(cairn_dbi_put(h, key, val, 0) == CAIRN_OK);
            cairn_rec_free(&b);
        }
        cairn_dbi_close(h);
    }

    /* a compressed blob in the main db */
    uint8_t raw[30000];
    for (size_t i = 0; i < sizeof(raw); i++)
        raw[i] = (uint8_t)((i / 23) % 11);
    uint8_t *comp;
    size_t clen;
    assert(cairn_lz_compress(raw, sizeof(raw), &comp, &clen) == CAIRN_OK);
    cairn_val bk = S("blob"), bv = {comp, clen};
    assert(cairn_put(t, bk, bv, 0) == CAIRN_OK);
    free(comp);

    cairn_txn_commit(t);
}

static void verify(cairn_db *db) {
    cairn_txn *t;
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);

    for (int i = 0; i < 200; i++) {
        char k[16], v[24];
        sprintf(k, "main%04d", i);
        sprintf(v, "plain-%d", i);
        cairn_val g;
        assert(cairn_get(t, S(k), &g) == CAIRN_OK);
        assert(g.size == strlen(v) && memcmp(g.data, v, g.size) == 0);
