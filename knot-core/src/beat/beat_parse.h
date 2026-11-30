#ifndef KNOT_BEAT_PARSE_H
#define KNOT_BEAT_PARSE_H

#include <stdbool.h>
#include <stddef.h>

#include "beat_math.h"
#include "knot/config.h"

/* One line of the schedule file, read into the shape the beat runs.
 *
 * The format is one line per row and nothing else, because the cable is the only
 * editor this board has and a person types this by hand:
 *
 *   # a comment, or a blank line
 *   once  <epoch-second>        <tool> [json]
 *   every <minutes>m            <tool> [json]
 *   daily <HH:MM> [days]        <tool> [json]
 *
 * `days` is `*`, a name (`mon`), a range (`mon-fri`) or a list (`sat,sun`), and
 * the parser only takes it as a day set when the whole word reads as one - a
 * tool named after a weekday would be a mistake worth failing on. Times are the
 * board's local hour as `time.utc_offset` gives it, never UTC: a person writes
 * the hour they will be looking at the panel.
 *
 * Nothing here reads a file or a clock, so a suite feeds it lines directly. */

typedef struct {
    knot_beat_entry_t entry;
    char tool[KNOT_NAME_MAX + 1];
    char args[KNOT_BEAT_ARGS + 1];
    uint16_t args_len;
} knot_beat_row_t;

typedef enum {
    KNOT_BEAT_LINE_OK = 0,
    KNOT_BEAT_LINE_BLANK,  /* a comment or nothing at all: not an error */
    KNOT_BEAT_LINE_BAD     /* nothing was written to `out`; see `why` */
} knot_beat_line_t;

/* Reads one line. `len` excludes the newline; trailing spacing is dropped. On
 * KNOT_BEAT_LINE_BAD, `*why` names the reason in a phrase a log line can carry,
 * and it points at a literal.
 *
 * `tool` is the row's tool name as written. Whether this build offers it is not
 * decided here: a schedule survives a build that dropped a row, and the firing
 * that cannot find its tool says so then. */
knot_beat_line_t knot_beat_parse(const char *line, size_t len, knot_beat_row_t *out,
                                 const char **why);

#endif
