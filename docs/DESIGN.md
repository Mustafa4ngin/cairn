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

The cell pointer array (an array of `uint16_t` little-endian offsets, one per
cell) immediately follows the header. Interior pages additionally store a
`uint32_t` rightmost-child page number directly after the header, before the
pointer array. Cell content is appended growing downward from the end of the
page toward `cell_top`.

### Cells

Leaf cell:

```
varint  key_len
varint  val_len          (total value length, even if spilled to overflow)
1 byte  cell_flags       bit 0: value stored inline; else first overflow page
key_len bytes  key
if inline:   val_len bytes  value
else:        4 bytes        first overflow page number
```

Interior cell:

```
varint  key_len
4 bytes child            page number of the child <= separator key
key_len bytes key
```

### Overflow pages

When a value does not fit inline it is split across a chain of overflow pages.
Each overflow page stores up to `page_size - sizeof(page_hdr)` payload bytes; the
`next` field of the page header links to the following page, or 0 at the end.
The total payload length is taken from the owning cell's `val_len`; the chain is
walked until that many bytes have been gathered.

### Freelist

Freed pages are tracked on a singly linked list of trunk pages. Each trunk page
header's `next` points to the following trunk; the trunk body is a `uint32_t`
count followed by that many `uint32_t` page numbers of free leaf pages.

## Write-ahead log

When opened read/write with WAL enabled, modified pages are first appended to
`<db>-wal` as frames, then checkpointed back into the main file. A WAL file is:

```
header:  magic "CairnWAL", page_size, salt(8), header checksum
frame*:  page_number(4), commit_flag(4), salt(8), frame checksum(4), page image
```

On open, if a WAL is present its frames are validated (salt + checksum) and the
committed prefix is replayed into the pager before normal operation. See
`src/wal.c`.

## Module map

| file            | responsibility                                        |
|-----------------|-------------------------------------------------------|
| `util.c`        | endian, varint, CRC-32, small helpers                 |
| `pager.c`       | page cache, file I/O, allocation, freelist            |
| `meta.c`        | meta page read/validate/commit                        |
| `wal.c`         | write-ahead log append, validation, recovery          |
| `btree.c`       | B+-tree search / insert / delete / rebalance          |
| `cursor.c`      | ordered iteration, seek                               |
| `txn.c`         | transaction lifecycle, copy-on-write bookkeeping      |
| `db.c`          | top-level open/close and the public API               |
