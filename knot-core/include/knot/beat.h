#ifndef KNOT_BEAT_H
#define KNOT_BEAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* What the board does when nobody is asking it anything.
 *
 * The beat owns one question and no answer: is a row of the schedule due, and if
 * it is, which tool does it name. It runs a tool and nothing else - no prompt, no
 * model, no turn - so a schedule can never spend a request or take the answer a
 * person was waiting for.
 *
 * Three rules keep it out of the turn's way, and all three are checks in this
 * file rather than promises in a document:
 *
 *   one core       the beat runs a tool only while the core is idle and no
 *                  question is held, and a question that arrives while a beat
 *                  tool is in flight waits for it - two tools running at once is
 *                  what the sink and every tool's own static state cannot carry
 *   one firing     a row that was not reached in time is recorded as missed
 *                  rather than run, and a backlog of periods is one firing and
 *                  not one per period
 *   one clock      no wall clock, nothing runs: a board that does not know the
 *                  hour must not run a nine o'clock brief at three
 *
 * The arithmetic is in `beat_math.c` and the format in `beat_parse.c`. This file
 * is the part that touches the volume, the settings and the tool table. */

/* Reads the schedule and the last firings. Called once, at boot, after the tree
 * is in place; a volume with no schedule file leaves the beat off. */
void knot_beat_start(void);

/* One step. Answers whether the beat holds the core: a tool it started is in
 * flight, so a question has to wait for the next step rather than take the wire
 * from under it. */
bool knot_beat_poll(void);

/* The same read `knot_beat_start` took, on demand: `board op reload` after a
 * person or the model wrote `/beat/schedule.txt`. Answers the rows now scheduled,
 * or -1 while a firing is in flight, because the row it is measuring from is not
 * the row a reload would replace it with. */
int knot_beat_reload(void);

/* The first line that read refused, with its reason, and empty when the whole
 * file was taken. A caller told only "0 rows" would have to guess which of the
 * lines it wrote the board could not use. */
const char *knot_beat_refused(void);

/* ---- the schedule read back, for a surface that shows it -----------------
 *
 * The agenda page reads the schedule without running it: these are the rows as
 * `knot_beat_start` parsed them, and the next point each will fire. They read
 * the beat's own storage and never touch the file, so a page can draw them at
 * frame tempo. */

/* How many rows are scheduled now. */
int knot_beat_count(void);

/* The next epoch a row fires, or 0 when the index is out of range, the row has
 * no next point (a spent once), or the board has no fix. The same arithmetic a
 * firing uses, asked forward instead of backward. */
int64_t knot_beat_next_due(int index);

/* The row's tool name and its argument (the words it will say), "" when the
 * index is out of range. The strings are the beat's own, not copies. */
const char *knot_beat_row_tool(int index);
const char *knot_beat_row_text(int index);

/* The tail of the firing account, newest last, into `out` up to `cap` bytes.
 * Returns the bytes written (without a terminator). A page shows the last few
 * lines: what the board did while nobody was in the room. */
int knot_beat_history(char *out, size_t cap);

#endif
