/*
 * `cairn` command-line tool. Thin wrapper over the public API for creating a
 * database, manipulating keys, scanning, and running the integrity checker.
 * It links against the internal header only to print low-level stats.
 *
 *   cairn <file> create [page_size]
 *   cairn <file> put <key> <value>
 *   cairn <file> get <key>
 *   cairn <file> del <key>
 *   cairn <file> scan
 *   cairn <file> seek <key>
 *   cairn <file> stat
 *   cairn <file> check
 */
#include "cairn_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static cairn_val sv(const char *s) {
    cairn_val v = {s, strlen(s)};
    return v;
}

static void print_escaped(const void *data, size_t n) {
    const unsigned char *p = data;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = p[i];
        if (c >= 0x20 && c < 0x7f)
            putchar(c);
        else
            printf("\\x%02x", c);
    }
}

static int usage(void) {
    fprintf(stderr,
            "usage: cairn <file> "
            "<create|put|get|del|scan|seek|stat|check|vacuum> [args]\n");
    return 2;
}

static int do_create(const char *path, int argc, char **argv) {
    cairn_options opts = {0};
    if (argc > 0)
        opts.page_size = (uint32_t)atoi(argv[0]);
    cairn_db *db;
    cairn_rc rc = cairn_open(path, CAIRN_CREATE | CAIRN_EXCL, &opts, &db);
    if (rc != CAIRN_OK) {
        fprintf(stderr, "create: %s\n", cairn_strerror(rc));
        return 1;
    }
    cairn_close(db);
    return 0;
}

static int do_write(const char *path, const char *op, int argc, char **argv) {
    cairn_db *db;
    cairn_rc rc = cairn_open(path, 0, NULL, &db);
    if (rc != CAIRN_OK) {
        fprintf(stderr, "open: %s\n", cairn_strerror(rc));
        return 1;
    }
    cairn_txn *txn;
    rc = cairn_txn_begin(db, 0, &txn);
    if (rc != CAIRN_OK) {
        fprintf(stderr, "begin: %s\n", cairn_strerror(rc));
        cairn_close(db);
        return 1;
    }
    if (strcmp(op, "put") == 0) {
        if (argc < 2) {
            cairn_txn_abort(txn);
            cairn_close(db);
            return usage();
        }
        rc = cairn_put(txn, sv(argv[0]), sv(argv[1]), 0);
    } else {
        if (argc < 1) {
            cairn_txn_abort(txn);
            cairn_close(db);
            return usage();
        }
        rc = cairn_del(txn, sv(argv[0]));
    }
    if (rc != CAIRN_OK) {
        fprintf(stderr, "%s: %s\n", op, cairn_strerror(rc));
        cairn_txn_abort(txn);
        cairn_close(db);
        return 1;
    }
    rc = cairn_txn_commit(txn);
    cairn_close(db);
    if (rc != CAIRN_OK) {
        fprintf(stderr, "commit: %s\n", cairn_strerror(rc));
        return 1;
    }
    return 0;
}

static int do_get(const char *path, int argc, char **argv) {
    if (argc < 1)
        return usage();
    cairn_db *db;
    cairn_rc rc = cairn_open(path, CAIRN_RDONLY, NULL, &db);
    if (rc != CAIRN_OK) {
        fprintf(stderr, "open: %s\n", cairn_strerror(rc));
        return 1;
    }
    cairn_txn *txn;
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &txn);
    cairn_val out;
    rc = cairn_get(txn, sv(argv[0]), &out);
    if (rc == CAIRN_OK) {
        print_escaped(out.data, out.size);
        putchar('\n');
    } else {
        fprintf(stderr, "get: %s\n", cairn_strerror(rc));
    }
    cairn_txn_commit(txn);
