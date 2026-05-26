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
