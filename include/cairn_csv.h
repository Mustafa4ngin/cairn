/*
 * cairn_csv - a streaming RFC 4180-style CSV reader used by the bulk import
 * tooling. Fields are comma separated and records newline separated; a field
 * may be double-quoted, in which case it may contain commas, newlines, and
 * doubled quotes ("") that decode to a single quote. The reader unescapes
 * quoted fields into an internal buffer and never reads past the input.
 */
#ifndef CAIRN_CSV_H
#define CAIRN_CSV_H

#include "cairn.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cairn_csv {
    const uint8_t *p;
    const uint8_t *end;
    uint8_t *buf; /* unescape scratch, grown as needed */
    size_t cap;
    int pending;  /* a trailing delimiter owes one final empty field */
} cairn_csv;

void cairn_csv_init(cairn_csv *c, const void *data, size_t len);
void cairn_csv_free(cairn_csv *c);

/* Read the next field. On success sets data and len to the (possibly
 * unescaped) field bytes and end_of_record to 1 if it ended a record. Returns 1
 * for a field, 0 at end of input, -1 on a malformed record. The returned bytes
 * stay valid until the next call. */
int cairn_csv_next(cairn_csv *c, const uint8_t **data, size_t *len,
                   int *end_of_record);

#ifdef __cplusplus
}
#endif

#endif /* CAIRN_CSV_H */
