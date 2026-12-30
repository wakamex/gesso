// Base64 (RFC 4648), written in one of three kinds and read in any of them.
#pragma once
#include <stddef.h>

typedef enum {
    GS_BASE64,        // + and /, padded with =: mail, HTTP's Basic sign-in, data: URLs
    GS_BASE64_PLAIN,  // + and /, without padding: SSH's key fingerprints
    GS_BASE64_URL,    // - and _, without padding: OAuth and JSON Web Tokens
} gs_base64_kind;

// Writes `n` bytes as text and a zero byte. Returns the text's length, or 0 when it does not fit:
// (n + 2) / 3 * 4 + 1 bytes always do.
size_t gs_base64_encode(const void *data, size_t n, gs_base64_kind kind, char *out, size_t size);
// Writes the bytes `n` characters of text stand for, whichever kind they are, up to the first =.
// Characters outside the alphabet, such as the line ends in mail, are skipped. Returns how many
// bytes, or 0 when they do not fit: n / 4 * 3 + 2 always do.
size_t gs_base64_decode(const char *text, size_t n, void *out, size_t size);
