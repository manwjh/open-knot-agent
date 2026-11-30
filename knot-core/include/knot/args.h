#ifndef KNOT_ARGS_H
#define KNOT_ARGS_H

#include <stddef.h>

/* The arguments object a model sent, read by key.
 *
 * One key's position says nothing about where another sits, so every lookup
 * starts from the start of the object. A value that does not fit the caller's
 * buffer is refused rather than clipped: a clipped script or path names
 * something the model did not write, and the refusal costs one turn. */
typedef enum {
    KNOT_ARG_ABSENT,    /* no such key, or not a string */
    KNOT_ARG_OK,
    KNOT_ARG_LONG       /* the value does not fit the caller's buffer */
} knot_arg_t;

knot_arg_t knot_arg_text(const char *args, size_t len, const char *key, char *out,
                         size_t cap);

/* A whole number, as JSON sends a count. A fraction or an exponent is absent
 * rather than rounded: a caller that asked for seconds must not receive a
 * number it did not recognise. `out` is untouched unless the answer is OK. */
knot_arg_t knot_arg_int(const char *args, size_t len, const char *key, long *out);

#endif
