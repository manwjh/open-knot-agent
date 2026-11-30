#ifndef KNOT_FRAME_H
#define KNOT_FRAME_H

#include <stdbool.h>
#include <stddef.h>

/* Knot Link Protocol: one message per line, four characters escaped. */
typedef struct {
    char t[16];
    char k[32];
    char v[768];
    char id[32];
} knot_frame_t;

/* Encodes one frame, newline included. Returns 0 when it does not fit. */
size_t knot_frame_encode(char *out, size_t cap, const char *t, const char *k,
                         const char *id, const char *v);

bool knot_frame_decode(const char *line, size_t len, knot_frame_t *out);

#endif
