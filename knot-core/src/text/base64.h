#ifndef KNOT_BASE64_H
#define KNOT_BASE64_H

#include <stddef.h>
#include <stdint.h>

/* Base64, because two wire formats need it: the realtime transcription socket
 * carries PCM as text, and the vision request carries a JPEG as a `data:` URL.
 * One encoder, so padding and the alphabet are decided once.
 *
 * Nothing here allocates: the caller owns the output and the bound. */

/* Bytes `knot_b64_encode` writes for `n` input bytes, without the terminator. */
size_t knot_b64_len(size_t n);

/* Encode `n` bytes into `out`, which must hold `knot_b64_len(n) + 1`. Writes a
 * terminator and answers the bytes written, or 0 when the buffer is too small -
 * a partial encoding is not a shorter answer, it is a different one. */
size_t knot_b64_encode(const uint8_t *in, size_t n, char *out, size_t cap);

#endif
