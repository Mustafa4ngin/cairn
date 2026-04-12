/* CSV reader tests: plain fields, quoting/escaping, embedded delimiters,
 * blank fields, CRLF, and malformed input. */
#include "cairn_csv.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

/* collect a whole record into arrays; returns field count, or -1 on error */
static int read_record(cairn_csv *c, char out[][64], int max) {
    int n = 0, eor = 0;
    while (n < max) {
        const uint8_t *d;
        size_t l;
        int rc = cairn_csv_next(c, &d, &l, &eor);
        if (rc == 0)
            return n; /* end of input */
        if (rc < 0)
            return -1;
        assert(l < 64);
        memcpy(out[n], d, l);
        out[n][l] = 0;
        n++;
        if (eor)
            break;
    }
    return n;
}

static void test_plain(void) {
    const char *in = "a,b,c\n1,2,3\n";
    cairn_csv c;
    cairn_csv_init(&c, in, strlen(in));
    char f[8][64];
    assert(read_record(&c, f, 8) == 3);
    assert(strcmp(f[0], "a") == 0 && strcmp(f[2], "c") == 0);
    assert(read_record(&c, f, 8) == 3);
    assert(strcmp(f[1], "2") == 0);
    assert(read_record(&c, f, 8) == 0);
    cairn_csv_free(&c);
}

static void test_quoting(void) {
    /* quoted field with comma, newline, and an escaped quote */
    const char *in = "\"a,b\",\"line1\nline2\",\"say \"\"hi\"\"\"\n";
    cairn_csv c;
    cairn_csv_init(&c, in, strlen(in));
    char f[8][64];
    assert(read_record(&c, f, 8) == 3);
    assert(strcmp(f[0], "a,b") == 0);
    assert(strcmp(f[1], "line1\nline2") == 0);
    assert(strcmp(f[2], "say \"hi\"") == 0);
    cairn_csv_free(&c);
}

static void test_blanks_and_crlf(void) {
    const char *in = "a,,c\r\n,,\r\n";
    cairn_csv c;
    cairn_csv_init(&c, in, strlen(in));
    char f[8][64];
    assert(read_record(&c, f, 8) == 3);
    assert(strcmp(f[0], "a") == 0 && strcmp(f[1], "") == 0 &&
           strcmp(f[2], "c") == 0);
    assert(read_record(&c, f, 8) == 3);
    assert(f[0][0] == 0 && f[1][0] == 0 && f[2][0] == 0);
    cairn_csv_free(&c);
}

static void test_malformed(void) {
    cairn_csv c;
    const uint8_t *d;
    size_t l;
    int eor;

    const char *unterm = "\"no closing quote";
    cairn_csv_init(&c, unterm, strlen(unterm));
    assert(cairn_csv_next(&c, &d, &l, &eor) == -1);
    cairn_csv_free(&c);

    const char *junk = "\"ab\"cd"; /* junk after a quoted field */
    cairn_csv_init(&c, junk, strlen(junk));
    assert(cairn_csv_next(&c, &d, &l, &eor) == -1);
    cairn_csv_free(&c);
}

int main(void) {
    test_plain();
    test_quoting();
    test_blanks_and_crlf();
    test_malformed();
    printf("test_csv: OK\n");
    return 0;
}
