#include "board_json.h"

#include <stdio.h>

/* One escaper for the two pages this board serves. The two copies it replaces
 * disagreed in the one way that matters - one stopped early and terminated, the
 * other returned `cap` and left the caller's `snprintf` to notice - so the
 * shared one keeps both shapes under two names rather than one shape that
 * surprises half its callers.
 *
 * Control characters become `\u00XX`: JSON has no other spelling for them, and a
 * raw newline would end a line of a reply that is read one line at a time. */

size_t k10_json_len(const char *s)
{
    size_t n = 2;

    for (; s && *s; s++) {
        const unsigned char c = (unsigned char)*s;

        n += (c == '"' || c == '\\') ? 2u : c < 0x20 ? 6u : 1u;
    }

    return n;
}

size_t k10_json_at(char *out, size_t cap, size_t at, const char *s)
{
    if (at < cap)
        out[at++] = '"';

    for (; s && *s; s++) {
        const unsigned char c = (unsigned char)*s;

        /* Seven is the widest one character writes (`\u00xx`), so a buffer with
         * less than that left is a buffer this character does not go in. */
        if (at + 7u >= cap)
            return cap;

        if (c == '"' || c == '\\') {
            out[at++] = '\\';
            out[at++] = (char)c;
        } else if (c < 0x20) {
            at += (size_t)snprintf(out + at, cap - at, "\\u%04x", c);
        } else {
            out[at++] = (char)c;
        }
    }

    if (at < cap)
        out[at++] = '"';

    return at;
}

size_t k10_json_field(char *out, size_t cap, const char *s)
{
    if (!out || cap == 0)
        return 0;

    size_t at = k10_json_at(out, cap, 0, s);

    if (at >= cap)
        at = cap - 1u;

    out[at] = '\0';
    return at;
}
