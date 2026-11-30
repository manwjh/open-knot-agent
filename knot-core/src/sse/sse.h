#ifndef KNOT_SSE_H
#define KNOT_SSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One SSE stream's line reader.
 *
 * An OpenAI-compatible endpoint streams its answer as Server-Sent Events: a run
 * of `data:` lines, one per delta, ended by a `data: [DONE]` line. The
 * conversation model and the vision model both read that stream, and both need
 * the same two facts per byte: is this the end of a line, and did that line
 * carry a payload. This reader answers those two, and the caller answers only
 * what its own payload means.
 *
 * The buffer is the caller's, because what one consumer can hold is not what
 * another can: a tool call's arguments line is wider than a vision delta line.
 * `line` is a place, not a value, so the caller owns where the bytes land - the
 * conversation model parks its three kilobytes in external RAM, and a reset of
 * the reader must not take that buffer away from it. */
typedef struct {
    char *line;         /* the caller's buffer, `cap` bytes */
    uint16_t cap;       /* the buffer's width, terminator not counted */
    uint16_t len;       /* bytes buffered before the next newline */
    bool discard;       /* the current event outgrew `line`; drop it whole */
} knot_sse_reader_t;

/* A complete SSE data payload.
 *
 * `done` is true for the `[DONE]` sentinel, the line that ends a stream; for it
 * `text` is NULL and `len` is zero. Otherwise `text`/`len` name the payload with
 * `data:`, one leading space and the trailing carriage return and spaces
 * removed. */
typedef void (*knot_sse_data_fn)(const char *text, size_t len, bool done,
                                 void *user);

/* Feed bytes of an SSE stream into `r`. Each complete `data:` line is handed to
 * `fn` as it arrives, so a long answer costs the caller's own result buffer and
 * never the whole stream. A line that outgrew the buffer is dropped whole and
 * logged once, rather than parsed as a truncated object that happens to look
 * like JSON. */
void knot_sse_feed(knot_sse_reader_t *r, const char *bytes, size_t len,
                   knot_sse_data_fn fn, void *user);

#endif
