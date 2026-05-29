/*
 * cairn_io - bulk import/export between CSV files and a Cairn database. On
 * import the first CSV field of each row becomes the key and the remaining
 * fields are packed into a typed record stored as the value. Export reverses
 * the process.
 *
 *   cairn_io <file> import <csv>
 *   cairn_io <file> export
 */
#define _POSIX_C_SOURCE 200809L
#include "cairn.h"
#include "cairn_csv.h"
#include "cairn_record.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }
    uint8_t *buf = malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    *len = got;
    return buf;
}

static int do_import(const char *dbpath, const char *csvpath) {
    size_t len;
    uint8_t *data = slurp(csvpath, &len);
    if (!data) {
        fprintf(stderr, "cannot read %s\n", csvpath);
        return 1;
    }

    cairn_db *db;
    if (cairn_open(dbpath, CAIRN_CREATE, NULL, &db) != CAIRN_OK) {
        free(data);
        return 1;
    }
    cairn_txn *t;
    cairn_txn_begin(db, 0, &t);

    cairn_csv csv;
    cairn_csv_init(&csv, data, len);

    long rows = 0;
    const uint8_t *fd;
    size_t fl;
    int eor;
    while (1) {
        int rc = cairn_csv_next(&csv, &fd, &fl, &eor);
        if (rc == 0)
            break;
        if (rc < 0) {
            fprintf(stderr, "csv parse error at row %ld\n", rows);
            break;
        }
        /* first field = key */
        uint8_t key[512];
        size_t klen = fl < sizeof(key) ? fl : sizeof(key);
        memcpy(key, fd, klen);

        cairn_rec_builder b;
        cairn_rec_init(&b);
        while (!eor) {
            rc = cairn_csv_next(&csv, &fd, &fl, &eor);
            if (rc <= 0)
                break;
            cairn_rec_add_text(&b, fd, fl);
        }
        size_t vlen;
        const uint8_t *val = cairn_rec_finish(&b, &vlen);
        cairn_val k = {key, klen}, v = {val, vlen};
        if (klen > 0)
            cairn_put(t, k, v, 0);
        cairn_rec_free(&b);
        rows++;
    }

    cairn_csv_free(&csv);
    cairn_rc cr = cairn_txn_commit(t);
    cairn_close(db);
    free(data);
    printf("imported %ld rows (%s)\n", rows, cairn_strerror(cr));
    return 0;
}

static void csv_emit(const uint8_t *s, size_t n) {
    int need_quote = 0;
    for (size_t i = 0; i < n; i++)
        if (s[i] == ',' || s[i] == '"' || s[i] == '\n' || s[i] == '\r')
            need_quote = 1;
    if (!need_quote) {
        fwrite(s, 1, n, stdout);
        return;
    }
    putchar('"');
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '"')
            putchar('"');
        putchar(s[i]);
    }
    putchar('"');
}

static int do_export(const char *dbpath) {
    cairn_db *db;
    if (cairn_open(dbpath, CAIRN_RDONLY, NULL, &db) != CAIRN_OK)
        return 1;
    cairn_txn *t;
    cairn_txn_begin(db, CAIRN_TXN_RDONLY, &t);
    cairn_cursor *c;
    cairn_cursor_open(t, &c);

    cairn_val k, v;
    for (cairn_rc rc = cairn_cursor_first(c, &k, &v); rc == CAIRN_OK;
         rc = cairn_cursor_next(c, &k, &v)) {
        csv_emit(k.data, k.size);
        cairn_rec_iter it;
        if (cairn_rec_iter_init(&it, v.data, v.size) == CAIRN_OK) {
            cairn_rec_field f;
            while (cairn_rec_iter_next(&it, &f) == 1) {
                putchar(',');
                if (f.type == CAIRN_REC_TEXT || f.type == CAIRN_REC_BLOB)
                    csv_emit(f.data, f.size);
                else if (f.type == CAIRN_REC_INT)
                    printf("%lld", (long long)f.i);
                else if (f.type == CAIRN_REC_REAL)
                    printf("%g", f.r);
            }
        }
        putchar('\n');
    }

    cairn_cursor_close(c);
    cairn_txn_commit(t);
    cairn_close(db);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: cairn_io <file> <import <csv>|export>\n");
        return 2;
    }
    if (strcmp(argv[2], "import") == 0 && argc >= 4)
        return do_import(argv[1], argv[3]);
    if (strcmp(argv[2], "export") == 0)
        return do_export(argv[1]);
    fprintf(stderr, "usage: cairn_io <file> <import <csv>|export>\n");
    return 2;
}
