/* Pager tests: page allocation/growth, write-back, cache eviction under a
 * small cache, and transaction rollback of uncommitted pages. */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PS 256
#define NPAGES 40

static int open_tmp(char *path) {
    strcpy(path, "/tmp/cairn-pager-XXXXXX");
    int fd = mkstemp(path);
    assert(fd >= 0);
    return fd;
}

static void mark_page(uint8_t *d, uint32_t pgno) {
    cairn_put_u32(d, 0xC0DE0000u | pgno);
    for (uint32_t i = 8; i < PS; i++)
        d[i] = (uint8_t)(pgno + i);
}

static void verify_page(const uint8_t *d, uint32_t pgno) {
    assert(cairn_get_u32(d) == (0xC0DE0000u | pgno));
    for (uint32_t i = 8; i < PS; i++)
        assert(d[i] == (uint8_t)(pgno + i));
}

int main(void) {
    char path[64];
    int fd = open_tmp(path);

    cairn_pager p;
    /* a deliberately tiny cache so most accesses miss and force eviction */
    assert(cairn_pager_open(&p, fd, PS, 0, false, 4) == CAIRN_OK);

    /* grow the file one page at a time */
    for (uint32_t i = 0; i < NPAGES; i++) {
        cairn_page *pg;
        assert(cairn_pager_get_new(&p, &pg) == CAIRN_OK);
        assert(pg->pgno == i);
        mark_page(pg->data, i);
        cairn_pager_mark_dirty(&p, pg);
        cairn_pager_unref(&p, pg);
    }
    assert(p.page_count == NPAGES);
    assert(cairn_pager_flush(&p) == CAIRN_OK);

    /* read every page back; with a 4-page cache this exercises eviction and
     * re-reads from disk */
    for (uint32_t i = 0; i < NPAGES; i++) {
        cairn_page *pg;
        assert(cairn_pager_get(&p, i, &pg) == CAIRN_OK);
        verify_page(pg->data, i);
        cairn_pager_unref(&p, pg);
    }

    /* out-of-range access is refused */
    cairn_page *bad;
    assert(cairn_pager_get(&p, NPAGES + 5, &bad) == CAIRN_CORRUPT);

    /* allocate some uncommitted pages, then roll back to the prior count */
    uint64_t before = p.page_count;
    for (int i = 0; i < 6; i++) {
        cairn_page *pg;
        assert(cairn_pager_get_new(&p, &pg) == CAIRN_OK);
        mark_page(pg->data, pg->pgno);
        cairn_pager_mark_dirty(&p, pg);
        cairn_pager_unref(&p, pg);
    }
    assert(p.page_count == before + 6);
    cairn_pager_rollback(&p, before);
    assert(p.page_count == before);
    assert(cairn_pager_get(&p, (uint32_t)before, &bad) == CAIRN_CORRUPT);

    cairn_pager_close(&p);
    close(fd);
    unlink(path);
    printf("test_pager: OK\n");
    return 0;
}
