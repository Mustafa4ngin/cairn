/*
 * cairn_inspect - low-level diagnostics. Prints the meta header, walks the page
 * array reporting each page's type and occupancy, and can hexdump a chosen
 * page. Reads the raw file through the pager; never modifies it.
 *
 *   cairn_inspect <file>            summary + page map
 *   cairn_inspect <file> <pageno>   hexdump a single page
 */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *type_name(uint8_t t) {
    switch (t) {
    case CAIRN_PAGE_FREE: return "free";
    case CAIRN_PAGE_LEAF: return "leaf";
    case CAIRN_PAGE_INTERIOR: return "interior";
    case CAIRN_PAGE_OVERFLOW: return "overflow";
    case CAIRN_PAGE_FREELIST: return "freelist";
    case CAIRN_PAGE_META: return "meta";
    default: return "?";
    }
}

static void hexdump(const uint8_t *d, uint32_t n) {
    for (uint32_t i = 0; i < n; i += 16) {
        printf("%06x  ", i);
        for (uint32_t j = 0; j < 16; j++) {
            if (i + j < n)
                printf("%02x ", d[i + j]);
            else
                printf("   ");
        }
        printf(" |");
        for (uint32_t j = 0; j < 16 && i + j < n; j++) {
            uint8_t c = d[i + j];
            putchar(c >= 0x20 && c < 0x7f ? c : '.');
        }
        printf("|\n");
    }
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: cairn_inspect <file> [pageno]\n");
        return 2;
    }
    cairn_db *db;
    cairn_rc rc = cairn_open(argv[1], CAIRN_RDONLY, NULL, &db);
    if (rc != CAIRN_OK) {
        fprintf(stderr, "open: %s\n", cairn_strerror(rc));
        return 1;
    }
    cairn_pager *p = &db->pager;
    uint32_t ps = p->page_size;

    printf("page_size=%u page_count=%llu root=%u freelist_head=%u txn=%llu\n",
           ps, (unsigned long long)p->page_count, db->working.root,
           db->working.freelist_head, (unsigned long long)db->working.txn_id);

    uint8_t *buf = malloc(ps);
    if (!buf) {
        cairn_close(db);
        return 1;
    }

    if (argc >= 3) {
        uint32_t pgno = (uint32_t)strtoul(argv[2], NULL, 0);
        if (pgno >= p->page_count || cairn_pager_read_raw(p, pgno, buf) != CAIRN_OK) {
            fprintf(stderr, "cannot read page %u\n", pgno);
            free(buf);
            cairn_close(db);
            return 1;
        }
        printf("--- page %u (%s) ---\n", pgno, type_name(node_type(buf)));
        hexdump(buf, ps);
    } else {
        for (uint64_t pgno = CAIRN_FIRST_DATA_PAGE; pgno < p->page_count;
             pgno++) {
            if (cairn_pager_read_raw(p, (uint32_t)pgno, buf) != CAIRN_OK)
                break;
            uint8_t t = node_type(buf);
            if (t == CAIRN_PAGE_LEAF || t == CAIRN_PAGE_INTERIOR)
                printf("page %4llu  %-8s  ncells=%u cell_top=%u frag=%u\n",
                       (unsigned long long)pgno, type_name(t), node_ncells(buf),
                       node_cell_top(buf), node_frag(buf));
            else
                printf("page %4llu  %-8s  next=%u\n", (unsigned long long)pgno,
                       type_name(t), node_next(buf));
        }
    }

    free(buf);
    cairn_close(db);
    return 0;
}
