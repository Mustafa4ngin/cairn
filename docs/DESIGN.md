# Cairn — design & on-disk format

Cairn is a small embedded transactional key/value store built around a single
database file plus an optional write-ahead log. It is a copy-on-write B+-tree
backed by a paging layer, in the spirit of LMDB and the SQLite pager, but with a
self-contained format and no external dependencies.

The goals, roughly in order:

1. Crash safety. A committed transaction survives power loss; a partial write is
   either fully applied on recovery or discarded.
2. Concurrent readers that never block the writer (MVCC via copy-on-write and a
   double meta page).
3. A compact, predictable file format that can be inspected with the `cairn`
   CLI.

## File layout

The database file is an array of fixed-size pages. The page size is chosen at
creation time, must be a power of two between 512 and 32768 (cell offsets are
16-bit), and is recorded in the meta pages. Page numbers are 0-based; page 0 and page 1 are the two meta
pages.

```
page 0      meta A
page 1      meta B
page 2..    tree / overflow / freelist pages
```

All multi-byte integers on disk are little-endian. Variable-length integers use
unsigned LEB128 (see `src/util.c`).

### Meta page

Each meta page is a `struct meta` written at the start of its page:

```
offset  size  field
0       8     magic            "CairnDB\0"
8       4     format_version   currently 1
12      4     page_size        bytes per page
16      4     flags            feature flags
20      8     page_count       number of allocated pages in the file
28      4     root             root page of the main tree (0 == empty tree)
32      4     freelist_head    first freelist trunk page (0 == none)
36      8     freelist_count   number of pages currently on the freelist
44      8     txn_id           monotonically increasing commit id
52      4     reserved
56      4     checksum         CRC-32 of bytes [0, 56)
```

A commit alternates between meta A and meta B. On open we read both, validate
the magic, page_size, and checksum of each, and pick the valid one with the
higher `txn_id`. If neither is valid the file is rejected as corrupt.

### Page header

Every non-meta page begins with a `struct page_hdr`:

```
offset  size  field
0       1     type        CAIRN_PAGE_{LEAF,INTERIOR,OVERFLOW,FREELIST}
1       1     flags
2       2     ncells      number of cells on this page
4       2     cell_top    offset of the lowest cell byte (content grows down)
6       2     frag        bytes lost to fragmentation
8       4     next        chain pointer (overflow / freelist), else 0
```
