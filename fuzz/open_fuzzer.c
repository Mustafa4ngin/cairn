/*
 * open_fuzzer: treat the input as a complete database file, open it read-only,
 * and force a full traversal — integrity check, an ordered cursor scan over the
 * main tree, seeks, and enumeration of every named sub-database (which parses
 * each catalog descriptor and walks the corresponding sub-tree). This drives the
 * meta/page/cell parsers, btree descent, overflow reassembly, the catalog, and
 * the cursor machinery over untrusted bytes.
 */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_SCAN_STEPS 200000
#define MAX_SUBDBS 256

static int write_tmp(const uint8_t *data, size_t size, char *path) {
    strcpy(path, "/tmp/cairn-fuzz-XXXXXX");
    int fd = mkstemp(path);
    if (fd < 0)
        return -1;
    size_t off = 0;
    while (off < size) {
        ssize_t n = write(fd, data + off, size - off);
        if (n <= 0) {
            close(fd);
            unlink(path);
            return -1;
        }
        off += (size_t)n;
    }
    close(fd);
    return 0;
}

static void scan_tree(cairn_cursor *cur) {
    cairn_val k, v;
    long steps = 0;
    for (cairn_rc rc = cairn_cursor_first(cur, &k, &v);
         rc == CAIRN_OK && steps < MAX_SCAN_STEPS;
         rc = cairn_cursor_next(cur, &k, &v))
        steps++;
}

/* Exercise the point-lookup path (btree_get) for the keys we can see. */
static void point_lookups(cairn_txn *txn) {
    cairn_cursor *cur;
    if (cairn_cursor_open(txn, &cur) != CAIRN_OK)
        return;
    cairn_val k, v;
    long n = 0;
    for (cairn_rc rc = cairn_cursor_first(cur, &k, &v);
         rc == CAIRN_OK && n < 4096;
         rc = cairn_cursor_next(cur, &k, &v), n++) {
        cairn_val g;
        cairn_get(txn, k, &g);
    }
    cairn_cursor_close(cur);
}

static void enumerate_named(cairn_txn *txn) {
    cairn_cursor *cat;
    if (cairn_catalog_cursor(txn, &cat) != CAIRN_OK)
        return;
    cairn_val name, desc;
    int count = 0;
    for (cairn_rc rc = cairn_cursor_first(cat, &name, &desc);
         rc == CAIRN_OK && count < MAX_SUBDBS;
         rc = cairn_cursor_next(cat, &name, &desc), count++) {
        if (name.size == 0 || name.size > 255)
            continue;
        char nm[256];
        memcpy(nm, name.data, name.size);
        nm[name.size] = 0;
        cairn_dbi *h;
        if (cairn_dbi_open(txn, nm, 0, &h) != CAIRN_OK)
            continue;
        cairn_cursor *sub;
        if (cairn_dbi_cursor(h, &sub) == CAIRN_OK) {
            scan_tree(sub);
            cairn_cursor_close(sub);
        }
        cairn_dbi_close(h);
    }
    cairn_cursor_close(cat);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 64 || size > (8u << 20))
        return 0;

    char path[64];
    if (write_tmp(data, size, path) != 0)
        return 0;

    cairn_db *db;
    cairn_rc rc = cairn_open(path, CAIRN_RDONLY, NULL, &db);
    if (rc != CAIRN_OK) {
        unlink(path);
        return 0;
    }

    cairn_check(db);

    cairn_txn *txn;
    if (cairn_txn_begin(db, CAIRN_TXN_RDONLY, &txn) == CAIRN_OK) {
        cairn_cursor *cur;
        if (cairn_cursor_open(txn, &cur) == CAIRN_OK) {
            scan_tree(cur);
            for (int i = 0; i < 4 && (size_t)(i * 4 + 4) <= size; i++) {
                cairn_val sk = {data + i * 4, 4};
                cairn_val ok, ov;
                cairn_cursor_seek(cur, sk, &ok, &ov);
            }
            cairn_cursor_close(cur);
        }
        point_lookups(txn);
        enumerate_named(txn);
        cairn_txn_commit(txn);
    }

    cairn_close(db);
    unlink(path);
    return 0;
}
