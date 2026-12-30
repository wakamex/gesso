#include "gs_base64.h"

#include <stdint.h>

size_t gs_base64_encode(const void *data, size_t n, gs_base64_kind kind, char *out, size_t size) {
    const char *set = kind == GS_BASE64_URL ? "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
                                            : "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const uint8_t *p = data;
    size_t len = n / 3 * 4 + (n % 3 ? (kind == GS_BASE64 ? 4 : n % 3 + 1) : 0);
    if (size) out[0] = 0;
    if (len >= size) return 0;
    for (size_t i = 0; i < len; i++) {
        size_t at = i / 4 * 3, k = i % 4;  // the group of three bytes, and which of its four characters
        uint32_t v = (at < n ? (uint32_t)p[at] << 16 : 0) | (at + 1 < n ? (uint32_t)p[at + 1] << 8 : 0) | (at + 2 < n ? p[at + 2] : 0);
        out[i] = at + k > n ? '=' : set[v >> (18 - 6 * k) & 63];
    }
    out[len] = 0;
    return len;
}

static int digit(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
}

size_t gs_base64_decode(const char *text, size_t n, void *out, size_t size) {
    uint8_t *to = out;
    size_t len = 0;
    uint32_t bits = 0;
    int have = 0;
    for (size_t i = 0; i < n && text[i] != '='; i++) {
        int d = digit(text[i]);
        if (d < 0) continue;
        bits = bits << 6 | (uint32_t)d, have += 6;
        if (have < 8) continue;
        if (len == size) return 0;
        have -= 8, to[len++] = (uint8_t)(bits >> have);
    }
    return len;
}
