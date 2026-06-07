/* Integration: use the record codec and lz compressor together with the
 * database, the way an application layered on Cairn would. */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"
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

static cairn_db *open_tmp(char *path) {
    strcpy(path, "/tmp/cairn-int-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    cairn_db *db;
    assert(cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, NULL, &db) == CAIRN_OK);
    return db;
}

/* store 200 typed records, then read them back and decode */
static void test_records_in_db(cairn_db *db) {
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);
    for (int i = 0; i < 200; i++) {
        cairn_rec_builder b;
        cairn_rec_init(&b);
        cairn_rec_add_int(&b, i);
        cairn_rec_add_int(&b, (int64_t)i * i - 7);
        char name[32];
        sprintf(name, "row-%d", i);
        cairn_rec_add_text(&b, name, strlen(name));
        cairn_rec_add_real(&b, i + 0.5);
        size_t len;
        const uint8_t *enc = cairn_rec_finish(&b, &len);

        char k[16];
        sprintf(k, "r%05d", i);
        cairn_val key = {k, strlen(k)}, val = {enc, len};
        assert(cairn_put(t, key, val, 0) == CAIRN_OK);
        cairn_rec_free(&b);
    }
    cairn_txn_commit(t);

    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    for (int i = 0; i < 200; i++) {
        char k[16];
        sprintf(k, "r%05d", i);
        cairn_val got;
        assert(cairn_get(t, S(k), &got) == CAIRN_OK);
