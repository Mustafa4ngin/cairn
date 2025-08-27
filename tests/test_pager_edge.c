/* Pager edge cases: persistence across pager reopen, double-pin refcounting,
 * and a cache large enough to hold every page. */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PS 256
#define NP 30

static void mark(uint8_t *d, uint32_t pgno) {
    cairn_put_u32(d, 0xABCD0000u | pgno);
    for (uint32_t i = 8; i < PS; i++)
        d[i] = (uint8_t)(pgno * 3 + i);
}
static void verify(const uint8_t *d, uint32_t pgno) {
    assert(cairn_get_u32(d) == (0xABCD0000u | pgno));
    for (uint32_t i = 8; i < PS; i++)
        assert(d[i] == (uint8_t)(pgno * 3 + i));
}

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-pe-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);

    cairn_pager p;
    assert(cairn_pager_open(&p, fd, PS, 0, false, 128) == CAIRN_OK);
    for (uint32_t i = 0; i < NP; i++) {
        cairn_page *pg;
        assert(cairn_pager_get_new(&p, &pg) == CAIRN_OK);
        mark(pg->data, i);
        cairn_pager_mark_dirty(&p, pg);
        cairn_pager_unref(&p, pg);
    }

    /* double-pin then double-unpin a page */
    cairn_page *a;
    assert(cairn_pager_get(&p, 3, &a) == CAIRN_OK);
    cairn_pager_ref(a);
    assert(a->refs == 2);
    cairn_pager_unref(&p, a);
    cairn_pager_unref(&p, a);

    assert(cairn_pager_sync(&p) == CAIRN_OK);
    cairn_pager_close(&p);

    /* reopen the pager on the same file and confirm everything persisted */
    assert(cairn_pager_open(&p, fd, PS, NP, false, 128) == CAIRN_OK);
    for (uint32_t i = 0; i < NP; i++) {
        cairn_page *pg;
        assert(cairn_pager_get(&p, i, &pg) == CAIRN_OK);
        verify(pg->data, i);
        cairn_pager_unref(&p, pg);
    }
    /* raw read matches the cached view */
    uint8_t raw[PS];
    assert(cairn_pager_read_raw(&p, 7, raw) == CAIRN_OK);
    verify(raw, 7);

    cairn_pager_close(&p);
    close(fd);
    unlink(path);
    printf("test_pager_edge: OK\n");
    return 0;
}
