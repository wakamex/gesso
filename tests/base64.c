// gs_base64 against RFC 4648's test vectors, in each kind, and read back.
#include <string.h>

#include "gs_base64.h"
#include "test.h"

void test_base64(void) {
    static const struct { const char *bytes, *padded, *plain; } vectors[] = {
        { "", "", "" }, { "f", "Zg==", "Zg" }, { "fo", "Zm8=", "Zm8" }, { "foo", "Zm9v", "Zm9v" },
        { "foob", "Zm9vYg==", "Zm9vYg" }, { "fooba", "Zm9vYmE=", "Zm9vYmE" }, { "foobar", "Zm9vYmFy", "Zm9vYmFy" },
    };
    char text[16], back[16];
    for (size_t i = 0; i < sizeof vectors / sizeof *vectors; i++) {
        size_t n = strlen(vectors[i].bytes);
        CHECK(gs_base64_encode(vectors[i].bytes, n, GS_BASE64, text, sizeof text) == strlen(vectors[i].padded) && !strcmp(text, vectors[i].padded));
        CHECK(gs_base64_decode(text, strlen(text), back, sizeof back) == n && !memcmp(back, vectors[i].bytes, n));
        CHECK(gs_base64_encode(vectors[i].bytes, n, GS_BASE64_PLAIN, text, sizeof text) == strlen(vectors[i].plain) && !strcmp(text, vectors[i].plain));
        CHECK(gs_base64_decode(text, strlen(text), back, sizeof back) == n && !memcmp(back, vectors[i].bytes, n));
    }
    // The two characters that differ, a line end inside, and buffers one byte too small.
    const unsigned char high[] = { 0xfb, 0xff, 0xfe };
    CHECK(gs_base64_encode(high, 3, GS_BASE64, text, sizeof text) == 4 && !strcmp(text, "+//+"));
    CHECK(gs_base64_encode(high, 3, GS_BASE64_URL, text, sizeof text) == 4 && !strcmp(text, "-__-"));
    CHECK(gs_base64_decode("-_\r\n/+", 6, back, 3) == 3 && !memcmp(back, high, 3));
    CHECK(gs_base64_encode("foo", 3, GS_BASE64, text, 5) == 4 && gs_base64_encode("foo", 3, GS_BASE64, text, 4) == 0);
    CHECK(gs_base64_decode("Zm9v", 4, back, 2) == 0);
}
