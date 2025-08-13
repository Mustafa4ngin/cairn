/* Unit tests for the low-level helpers: varints, CRC-32, endian access. */
#include "cairn_internal.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_varint_roundtrip(void) {
    uint64_t values[] = {0,
                         1,
                         126,
                         127,
                         128,
                         129,
                         16383,
                         16384,
                         16385,
                         2097151,
                         2097152,
                         0xFFFFFFFFull,
                         0x100000000ull,
                         0x7FFFFFFFFFFFFFFFull,
                         0xFFFFFFFFFFFFFFFFull};
    uint8_t buf[16];
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        memset(buf, 0xAA, sizeof(buf));
        int w = cairn_varint_encode(buf, buf + sizeof(buf), values[i]);
        assert(w > 0 && w <= 10);
        assert(w == cairn_varint_len(values[i]));
        uint64_t got = 0;
        int r = cairn_varint_decode(buf, buf + sizeof(buf), &got);
        assert(r == w);
        assert(got == values[i]);
    }
}

static void test_varint_truncation(void) {
    uint8_t buf[4] = {0x80, 0x80, 0x80, 0x80}; /* never terminates in range */
    uint64_t out;
    assert(cairn_varint_decode(buf, buf + 4, &out) == 0);

    /* a one-byte buffer holding a continuation byte cannot complete */
    uint8_t one[1] = {0x81};
    assert(cairn_varint_decode(one, one + 1, &out) == 0);

    /* encode refuses to overrun the output */
    uint8_t small[1];
    assert(cairn_varint_encode(small, small + 1, 300) == 0);
}

static void test_crc32(void) {
    /* The canonical CRC-32 of "123456789" is 0xCBF43926. */
    assert(cairn_crc32(0, "123456789", 9) == 0xCBF43926u);
    assert(cairn_crc32(0, "", 0) == 0u);

    /* Chaining must equal a single pass over the concatenation. */
    const char *s = "the quick brown fox";
    uint32_t whole = cairn_crc32(0, s, strlen(s));
    uint32_t part = cairn_crc32(0, s, 9);
    part = cairn_crc32(part, s + 9, strlen(s) - 9);
    assert(whole == part);
}

static void test_endian(void) {
    uint8_t buf[8];
    cairn_put_u16(buf, 0x1234);
    assert(buf[0] == 0x34 && buf[1] == 0x12);
    assert(cairn_get_u16(buf) == 0x1234);

    cairn_put_u32(buf, 0xDEADBEEFu);
    assert(cairn_get_u32(buf) == 0xDEADBEEFu);
    assert(buf[0] == 0xEF && buf[3] == 0xDE);

    cairn_put_u64(buf, 0x0123456789ABCDEFull);
    assert(cairn_get_u64(buf) == 0x0123456789ABCDEFull);
}

int main(void) {
    test_varint_roundtrip();
    test_varint_truncation();
    test_crc32();
    test_endian();
    printf("test_util: OK\n");
    return 0;
}
