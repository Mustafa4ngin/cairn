# Cairn

Cairn is a small embedded transactional key/value store written in portable C11
with no external dependencies. It keeps all data in a single file using a
copy-on-write-friendly paging layer and a B+-tree, in the spirit of LMDB and the
SQLite pager, but with a self-contained on-disk format.

## Features

- **Single file, zero dependencies.** Just `libcairn.a` and `cairn.h`.
- **ACID-ish transactions** with a single writer and lock-free readers, built on
  two alternating meta pages so a crash always leaves a consistent root.
- **Ordered cursors** for forward/backward iteration and range seeks.
- **Large values** spill transparently to overflow-page chains.
- **Named sub-databases** — many independent key spaces in one file, tracked in
  a catalog tree.
- **A write-ahead log** for crash recovery.
- **Companion codecs**: a typed record serializer (`cairn_record.h`) and an LZSS
  value compressor (`cairn_lz.h`), plus a CSV reader (`cairn_csv.h`) for bulk
  import.

## Building

```sh
make                      # libcairn.a + the cairn tools
make test                 # run the unit tests
make SANITIZE=address,undefined test   # tests under ASan/UBSan
```

## Library example

```c
#include "cairn.h"

cairn_db *db;
cairn_open("data.db", CAIRN_CREATE, NULL, &db);

cairn_txn *txn;
cairn_txn_begin(db, 0, &txn);

cairn_val key = {"hello", 5}, val = {"world", 5};
cairn_put(txn, key, val, 0);

cairn_val got;
if (cairn_get(txn, key, &got) == CAIRN_OK)
    fwrite(got.data, 1, got.size, stdout);

cairn_txn_commit(txn);
cairn_close(db);
```

## Command-line tools

```sh
cairn data.db create [page_size]
cairn data.db put <key> <value>
cairn data.db get <key>
cairn data.db scan
cairn data.db check          # verify structural integrity
cairn_inspect data.db        # dump the page map / a page
cairn_bench data.db 100000   # throughput micro-benchmark
```

## On-disk format

See [docs/DESIGN.md](docs/DESIGN.md) for the full specification: meta pages,
page and cell layout, overflow chains, the freelist, and the write-ahead log.

## Layout

```
include/   public headers (cairn.h, cairn_record.h, cairn_lz.h, cairn_csv.h)
src/       implementation
tools/     command-line utilities
tests/     unit and stress tests
fuzz/      libFuzzer harnesses + seed corpora
docs/      design documentation
```

## Fuzzing

The `fuzz/` directory contains libFuzzer harnesses for the file parser
(`open_fuzzer`), the WAL recovery path (`wal_fuzzer`), the write path
(`ops_fuzzer`), and the standalone codecs (`record_fuzzer`, `lz_fuzzer`,
`csv_fuzzer`). They build under ClusterFuzzLite via `.clusterfuzzlite/build.sh`.

## License

MIT. See LICENSE.
