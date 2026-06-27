#!/bin/bash -eu
# ClusterFuzzLite build entry point. Builds every fuzzing harness into $OUT.
# Run with the repository as $SRC and as the working directory.

cd "$SRC"

SRCS="src/util.c src/pager.c src/meta.c src/node.c src/txn.c \
      src/btree.c src/cursor.c src/db.c src/wal.c src/check.c src/record.c \
      src/lz.c src/named.c src/csv.c src/copy.c src/archive.c src/stat.c"

for target in open wal ops record lz csv archive; do
    "$CC" $CFLAGS -Iinclude -Isrc \
        $LIB_FUZZING_ENGINE \
        "fuzz/${target}_fuzzer.c" $SRCS \
        -o "$OUT/${target}_fuzzer"
done

# Per-harness seed corpora (packaged by the platform if present); also emit the
# OSS-Fuzz-style seed zips so either discovery path works.
for target in open wal ops record lz csv archive; do
    if [ -d "fuzz/corpus/${target}_fuzzer" ]; then
        (cd "fuzz/corpus/${target}_fuzzer" && \
            zip -q -r "$OUT/${target}_fuzzer_seed_corpus.zip" .) || true
    fi
done

# Optional fuzzing dictionary.
if [ -f fuzz/dictionary.txt ]; then
    for target in open wal ops record lz csv archive; do
        cp fuzz/dictionary.txt "$OUT/${target}_fuzzer.dict"
    done
fi
