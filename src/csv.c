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
        /* quoted field: decode into scratch */
        c->p++;
        size_t n = 0;
        for (;;) {
            if (c->p >= c->end)
                return -1; /* unterminated quote */
            uint8_t ch = *c->p++;
            if (ch == '"') {
                if (c->p < c->end && *c->p == '"') {
                    if (reserve(c, n + 1) != 0)
                        return -1;
                    c->buf[n++] = '"';
                    c->p++;
                } else {
                    break; /* closing quote */
                }
            } else {
                if (reserve(c, n + 1) != 0)
                    return -1;
                c->buf[n++] = ch;
            }
        }
        /* after the closing quote only a delimiter or EOR may follow */
        if (c->p >= c->end) {
            *end_of_record = 1;
            c->pending = 0;
        } else if (*c->p == ',') {
            c->p++;
            c->pending = 1;
        } else if (*c->p == '\n' || *c->p == '\r') {
            eat_newline(c);
            *end_of_record = 1;
            c->pending = 0;
        } else {
            return -1; /* junk after quoted field */
        }
        *data = c->buf ? c->buf : (const uint8_t *)"";
        *len = n;
        return 1;
    }

    /* unquoted field: view into the input up to the next delimiter */
    const uint8_t *start = c->p;
    while (c->p < c->end && *c->p != ',' && *c->p != '\n' && *c->p != '\r')
        c->p++;
    *data = start;
    *len = (size_t)(c->p - start);

    if (c->p >= c->end) {
        *end_of_record = 1;
        c->pending = 0;
    } else if (*c->p == ',') {
        c->p++;
        c->pending = 1;
    } else {
        eat_newline(c);
        *end_of_record = 1;
        c->pending = 0;
    }
    return 1;
}
