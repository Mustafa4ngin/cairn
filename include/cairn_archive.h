/*
 * cairn_archive - a portable, self-describing dump format for backing up and
 * restoring a database (the main database plus every named one). An archive is
 * an 8-byte magic followed by a stream of frames:
 *
 *   kind=0 END
 *   kind=1 MAIN                      select the main database
 *   kind=2 NAMED   u16 len, name     select/create a named database
 *   kind=3 ENTRY   u32 klen,key,u32 vlen,val   put into the selected database
 *
 * The replay parser bounds-checks every length against the buffer.
 */
#ifndef CAIRN_ARCHIVE_H
#define CAIRN_ARCHIVE_H

#include "cairn.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum cairn_ar_kind {
    CAIRN_AR_END = 0,
    CAIRN_AR_MAIN = 1,
    CAIRN_AR_NAMED = 2,
    CAIRN_AR_ENTRY = 3
};

typedef struct cairn_ar_event {
    int kind;
    const uint8_t *name;
    uint32_t namelen;
    const uint8_t *key;
    uint32_t klen;
    const uint8_t *val;
    uint32_t vlen;
} cairn_ar_event;

typedef cairn_rc (*cairn_ar_cb)(void *ctx, const cairn_ar_event *ev);

/* Parse an archive image, invoking `cb` per frame. The entry point exercised by
 * the archive fuzzer. */
cairn_rc cairn_archive_replay(const void *data, size_t len, cairn_ar_cb cb,
                              void *ctx);

/* Write every entry of `db` to `path` as an archive. */
cairn_rc cairn_archive_dump(cairn_db *db, const char *path);

/* Load an archive from `path` into `db` (applied in one transaction). */
cairn_rc cairn_archive_load(cairn_db *db, const char *path);

#ifdef __cplusplus
}
#endif

#endif /* CAIRN_ARCHIVE_H */
