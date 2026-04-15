/* CSV reader edge cases: large inputs, missing trailing newline, long fields,
 * empty input, and bare delimiters. */
#include "cairn_csv.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int count_fields(const char *s, size_t n, int *records) {
    cairn_csv c;
    cairn_csv_init(&c, s, n);
    const uint8_t *d;
    size_t l;
    int eor, fields = 0, recs = 0, rc;
    while ((rc = cairn_csv_next(&c, &d, &l, &eor)) == 1) {
        fields++;
        if (eor)
            recs++;
    }
    cairn_csv_free(&c);
    if (records)
        *records = recs;
    return rc == 0 ? fields : -1;
}

int main(void) {
    /* empty input yields no fields */
    int recs;
    assert(count_fields("", 0, &recs) == 0);

    /* no trailing newline still yields the final record */
    assert(count_fields("a,b,c", 5, &recs) == 3 && recs == 1);

    /* trailing newline does not create an extra empty record */
    assert(count_fields("a\nb\n", 4, &recs) == 2 && recs == 2);

    /* a line of bare commas is N+1 empty fields */
    assert(count_fields(",,,", 3, &recs) == 4 && recs == 1);

    /* a long field is returned intact */
    {
        size_t n = 50000;
        char *buf = malloc(n + 2);
        memset(buf, 'x', n);
        buf[n] = '\n';
        cairn_csv c;
        cairn_csv_init(&c, buf, n + 1);
        const uint8_t *d;
        size_t l;
        int eor;
        assert(cairn_csv_next(&c, &d, &l, &eor) == 1);
        assert(l == n && eor == 1);
        cairn_csv_free(&c);
        free(buf);
    }

    /* a large many-row document */
    {
        size_t cap = 100000;
        char *buf = malloc(cap);
        size_t off = 0;
        int rows = 0;
        while (off < cap - 40) {
            off += (size_t)sprintf(buf + off, "row%d,%d,\"q,%d\"\n", rows, rows,
                                   rows);
            rows++;
        }
        int r;
        int f = count_fields(buf, off, &r);
        assert(f == rows * 3 && r == rows);
        free(buf);
    }

    printf("test_csv_edge: OK\n");
    return 0;
}
