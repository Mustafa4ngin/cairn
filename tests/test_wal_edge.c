/* WAL replay edge cases: multiple commit points, version mismatch, trailing
 * garbage after the last good frame, and salt changes mid-stream. */
#define _POSIX_C_SOURCE 200809L
#include "cairn_internal.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PS 512

typedef struct {
    int n;
} counter;

static cairn_rc count_cb(void *ctx, uint32_t pgno, const uint8_t *page,
                         uint32_t ps) {
    (void)pgno;
    (void)page;
    (void)ps;
    ((counter *)ctx)->n++;
    return CAIRN_OK;
}

static uint8_t *slurp(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    off_t sz = lseek(fd, 0, SEEK_END);
    uint8_t *buf = malloc((size_t)sz);
    assert(pread(fd, buf, (size_t)sz, 0) == (ssize_t)sz);
    close(fd);
    *len = (size_t)sz;
    return buf;
}

int main(void) {
    char path[64];
    strcpy(path, "/tmp/cairn-wale-XXXXXX");
    int fd = mkstemp(path);
    close(fd);

    /* five frames; commit flags on #2 and #4 (1-based) => last commit is #4 */
    cairn_wal_writer w;
    assert(cairn_wal_writer_open(&w, path, PS, 0xCAFEull) == CAIRN_OK);
    uint8_t page[PS];
    for (int i = 0; i < 5; i++) {
        memset(page, i, PS);
        int commit = (i == 1 || i == 3);
        assert(cairn_wal_writer_frame(&w, (uint32_t)(i + 2), page, commit) ==
               CAIRN_OK);
    }
    cairn_wal_writer_close(&w);

    size_t len;
    uint8_t *buf = slurp(path, &len);

    /* replay applies everything up to and including the last commit (4 frames) */
    counter c = {0};
    assert(cairn_wal_replay(buf, len, count_cb, &c) == CAIRN_OK);
    assert(c.n == 4);

    /* trailing garbage past the last full frame is ignored */
    size_t len2 = len + 7;
    uint8_t *buf2 = malloc(len2);
    memcpy(buf2, buf, len);
    memset(buf2 + len, 0xAB, 7);
    c.n = 0;
    assert(cairn_wal_replay(buf2, len2, count_cb, &c) == CAIRN_OK);
    assert(c.n == 4);
    free(buf2);

    /* a bad version is rejected outright */
    uint8_t *buf3 = malloc(len);
    memcpy(buf3, buf, len);
    buf3[WAL_OFF_VERSION] = 99;
    /* fix header CRC so it passes magic+crc and reaches the version check */
    cairn_put_u32(buf3 + WAL_OFF_HDR_CRC, cairn_crc32(0, buf3, WAL_OFF_HDR_CRC));
    c.n = 0;
    assert(cairn_wal_replay(buf3, len, count_cb, &c) == CAIRN_VERSION);
    free(buf3);

    /* changing the salt of the third frame stops replay before it: only the
     * first commit (frame #2) remains durable */
    uint8_t *buf4 = malloc(len);
    memcpy(buf4, buf, len);
    size_t frame_size = CAIRN_WAL_FRAME_HDR + PS;
    size_t f3 = CAIRN_WAL_HDR_SIZE + 2 * frame_size; /* third frame */
    buf4[f3 + WFR_OFF_SALT] ^= 0xFF;
    c.n = 0;
    assert(cairn_wal_replay(buf4, len, count_cb, &c) == CAIRN_OK);
    assert(c.n == 2); /* frames #1,#2; #2 was a commit */
    free(buf4);

    free(buf);
    unlink(path);
    printf("test_wal_edge: OK\n");
    return 0;
}
