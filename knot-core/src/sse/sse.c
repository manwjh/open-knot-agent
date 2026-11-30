#include "sse/sse.h"

#include "knot/log.h"

#include <string.h>

/* One buffered line, judged as an SSE line. `data:` carries a payload, `data:
 * [DONE]` ends the stream, and everything else - a blank line, an event name, a
 * comment - is framing. The `data:` prefix and its leading space are stripped
 * here so a callback never sees wire punctuation, and the trailing `\r` and
 * spaces are stripped too because a peer may end a line with either newline and
 * a JSON payload's tail is not the caller's business. */
static void dispatch(knot_sse_reader_t *r, knot_sse_data_fn fn, void *user)
{
    size_t len = r->len;

    while (len > 0 && (r->line[len - 1] == '\r' || r->line[len - 1] == ' '))
        len--;

    if (len < 5 || memcmp(r->line, "data:", 5) != 0)
        return;

    const char *text = r->line + 5;
    len -= 5;

    while (len > 0 && *text == ' ') {
        text++;
        len--;
    }

    if (len == 6 && memcmp(text, "[DONE]", 6) == 0) {
        fn(NULL, 0, true, user);
        return;
    }

    fn(text, len, false, user);
}

void knot_sse_feed(knot_sse_reader_t *r, const char *bytes, size_t len,
                   knot_sse_data_fn fn, void *user)
{
    for (size_t i = 0; i < len; i++) {
        char ch = bytes[i];

        if (ch == '\n') {
            /* A line the buffer could not hold is not half a line: the bytes
             * after the overflow are the tail of one event, and feeding them as
             * a fresh one would hand the parser a truncated object that happens
             * to look like JSON. It is dropped whole and said once, so a
             * gateway whose events outgrew the buffer reads as a limit rather
             * than as a board that answers nothing. */
            if (r->discard) {
                r->discard = false;
                knot_log(KNOT_LOG_ERROR,
                         "sse: an event passed %u bytes and was dropped whole",
                         (unsigned)r->cap);
            } else {
                dispatch(r, fn, user);
            }
            r->len = 0;
        } else if (r->len + 1 < r->cap) {
            r->line[r->len++] = ch;
        } else if (!r->discard) {
            r->discard = true;
            r->len = 0;
        }
    }
}
