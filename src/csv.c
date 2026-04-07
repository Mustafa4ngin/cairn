/*
 * CSV reader implementation. Unquoted fields are returned as a view straight
 * into the input; quoted fields are decoded into a reusable scratch buffer so
 * that doubled quotes collapse and embedded delimiters are preserved.
 */
#include "cairn_csv.h"

#include <stdlib.h>
#include <string.h>

void cairn_csv_init(cairn_csv *c, const void *data, size_t len) {
    c->p = data;
    c->end = (const uint8_t *)data + len;
    c->buf = NULL;
    c->cap = 0;
    c->pending = 0;
}

void cairn_csv_free(cairn_csv *c) {
    free(c->buf);
    c->buf = NULL;
    c->cap = 0;
}

static int reserve(cairn_csv *c, size_t need) {
    if (need <= c->cap)
        return 0;
    size_t cap = c->cap ? c->cap : 64;
    while (cap < need)
        cap *= 2;
    uint8_t *nb = realloc(c->buf, cap);
    if (!nb)
        return -1;
    c->buf = nb;
    c->cap = cap;
    return 0;
}

/* consume a record terminator (\n, \r, or \r\n) if present at p */
static void eat_newline(cairn_csv *c) {
    if (c->p < c->end && *c->p == '\r')
        c->p++;
    if (c->p < c->end && *c->p == '\n')
        c->p++;
}

int cairn_csv_next(cairn_csv *c, const uint8_t **data, size_t *len,
                   int *end_of_record) {
    *end_of_record = 0;
    if (c->p >= c->end) {
        if (c->pending) { /* a trailing delimiter owes a final empty field */
            c->pending = 0;
            *data = (const uint8_t *)"";
            *len = 0;
            *end_of_record = 1;
            return 1;
        }
        return 0;
    }

    if (*c->p == '"') {
