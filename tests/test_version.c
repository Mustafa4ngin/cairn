/* Diagnostic strings: version string and a message for every status code. */
#include "cairn.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    const char *ver = cairn_version_string();
    assert(ver && strlen(ver) > 0);

    cairn_rc codes[] = {CAIRN_OK,       CAIRN_NOTFOUND, CAIRN_CORRUPT,
                        CAIRN_IOERR,    CAIRN_NOMEM,    CAIRN_INVAL,
                        CAIRN_FULL,     CAIRN_READONLY, CAIRN_CONFLICT,
                        CAIRN_BUSY,     CAIRN_VERSION,  CAIRN_EXISTS};
    for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
        const char *m = cairn_strerror(codes[i]);
        assert(m && strlen(m) > 0);
    }
    /* an out-of-range code still yields a non-NULL string */
    assert(cairn_strerror((cairn_rc)123) != NULL);
    assert(cairn_strerror((cairn_rc)-999) != NULL);

    printf("test_version: OK (%s)\n", ver);
    return 0;
}
