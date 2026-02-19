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
    cairn_close(db);
    return rc == CAIRN_OK ? 0 : 1;
}

static int do_scan(const char *path, const char *seek_key) {
    cairn_db *db;
    cairn_rc rc = cairn_open(path, CAIRN_RDONLY, NULL, &db);
    if (rc != CAIRN_OK) {
        fprintf(stderr, "open: %s\n", cairn_strerror(rc));
        return 1;
    }
    cairn_txn *txn;
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &txn);
    cairn_cursor *cur;
    cairn_cursor_open(txn, &cur);
    cairn_val k, v;
    if (seek_key)
        rc = cairn_cursor_seek(cur, sv(seek_key), &k, &v);
    else
        rc = cairn_cursor_first(cur, &k, &v);
    long count = 0;
    while (rc == CAIRN_OK) {
        print_escaped(k.data, k.size);
        printf(" = ");
        print_escaped(v.data, v.size);
        putchar('\n');
        count++;
        rc = cairn_cursor_next(cur, &k, &v);
    }
    fprintf(stderr, "(%ld entries)\n", count);
    cairn_cursor_close(cur);
    cairn_txn_commit(txn);
    cairn_close(db);
    return 0;
}

static int do_stat(const char *path) {
    cairn_db *db;
    cairn_rc rc = cairn_open(path, CAIRN_RDONLY, NULL, &db);
    if (rc != CAIRN_OK) {
        fprintf(stderr, "open: %s\n", cairn_strerror(rc));
        return 1;
    }
    printf("version       %s\n", cairn_version_string());
    printf("page_size     %u\n", db->working.page_size);
    printf("page_count    %llu\n", (unsigned long long)db->pager.page_count);
    printf("root          %u\n", db->working.root);
    printf("freelist_head %u\n", db->working.freelist_head);
    printf("freelist_cnt  %llu\n",
           (unsigned long long)db->working.freelist_count);
    printf("txn_id        %llu\n", (unsigned long long)db->working.txn_id);

    cairn_stats st;
    if (cairn_stat(db, &st) == CAIRN_OK) {
        printf("entries       %llu\n", (unsigned long long)st.entries);
        printf("depth         %u\n", st.depth);
        printf("named_dbs     %llu\n", (unsigned long long)st.named_dbs);
        printf("free_pages    %llu\n", (unsigned long long)st.free_pages);
    }
    cairn_close(db);
    return 0;
}

static int do_vacuum(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s.vacuum.tmp", path);
    remove(tmp);
    cairn_rc rc = cairn_copy(path, tmp);
    if (rc != CAIRN_OK) {
        fprintf(stderr, "vacuum: %s\n", cairn_strerror(rc));
        remove(tmp);
        return 1;
    }
    if (rename(tmp, path) != 0) {
        perror("rename");
        remove(tmp);
        return 1;
    }
    printf("vacuum: ok\n");
    return 0;
}

static int do_check(const char *path) {
    cairn_db *db;
    cairn_rc rc = cairn_open(path, CAIRN_RDONLY, NULL, &db);
    if (rc != CAIRN_OK) {
        fprintf(stderr, "open: %s\n", cairn_strerror(rc));
        return 1;
    }
    rc = cairn_check(db);
    cairn_close(db);
    printf("check: %s\n", rc == CAIRN_OK ? "ok" : cairn_strerror(rc));
    return rc == CAIRN_OK ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc < 3)
        return usage();
    const char *path = argv[1];
    const char *cmd = argv[2];
    int rest = argc - 3;
    char **args = argv + 3;

    if (strcmp(cmd, "create") == 0)
        return do_create(path, rest, args);
    if (strcmp(cmd, "put") == 0 || strcmp(cmd, "del") == 0)
        return do_write(path, cmd, rest, args);
    if (strcmp(cmd, "get") == 0)
        return do_get(path, rest, args);
    if (strcmp(cmd, "scan") == 0)
        return do_scan(path, NULL);
    if (strcmp(cmd, "seek") == 0)
        return do_scan(path, rest > 0 ? args[0] : NULL);
    if (strcmp(cmd, "stat") == 0)
        return do_stat(path);
    if (strcmp(cmd, "check") == 0)
        return do_check(path);
    if (strcmp(cmd, "vacuum") == 0)
        return do_vacuum(path);
    return usage();
}
