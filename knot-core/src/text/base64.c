#include "text/base64.h"

#include <string.h>

static const char ALPHABET[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t knot_b64_len(size_t n)
{
    return (n + 2u) / 3u * 4u;
}

size_t knot_b64_encode(const uint8_t *in, size_t n, char *out, size_t cap)
{
    size_t need = knot_b64_len(n);
    size_t o = 0;

    if (!in || !out || cap < need + 1u)
        return 0;

    for (size_t i = 0; i < n; i += 3u) {
        uint32_t v = (uint32_t)in[i] << 16;
        size_t left = n - i;

        if (left > 1u)
            v |= (uint32_t)in[i + 1u] << 8;
        if (left > 2u)
            v |= in[i + 2u];

        out[o++] = ALPHABET[(v >> 18) & 0x3f];
        out[o++] = ALPHABET[(v >> 12) & 0x3f];
        out[o++] = left > 1u ? ALPHABET[(v >> 6) & 0x3f] : '=';
        out[o++] = left > 2u ? ALPHABET[v & 0x3f] : '=';
    }

    out[o] = '\0';
    return o;
}
