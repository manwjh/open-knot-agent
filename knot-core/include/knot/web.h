#ifndef KNOT_WEB_H
#define KNOT_WEB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The chat page's data plane: a ring of recent frames, the cursor a page reads
 * them by, and the one question a page may have waiting.
 *
 * The HTTP server is the board's, because a socket is. What a board would
 * otherwise rewrite identically - which frames a page sees, where a read starts,
 * what a wrapped ring means, and how a question becomes a turn - is here, so the
 * page (`web/chat.html`) and the protocol it reads (`doc/link.md`) have one
 * owner instead of one per board.
 *
 * The storage is the board's, because placement is a memory decision the core
 * cannot make: 24 KB of internal RAM is a turn's margin on a board that has
 * PSRAM, and a board without it may want four rows. The core lays the rows out
 * in the words it is given and owns everything else. */

/* Take the ring's storage and start observing the session. Returns the number of
 * rows the buffer holds, or 0 when it is too small (two rows and the question
 * slot are the minimum). Call after `knot_init`, on the task that will run the
 * loop. */
unsigned knot_web_init(uint32_t *storage, size_t bytes);

/* The next frames after `since`, as the JSON body a page reads:

 *   {"cursor":N,"busy":false,"lost":false,"more":false,"rows":[{...},{...}]}
 *
 * `since` is the cursor a previous reply returned; 0 means "from the oldest row
 * kept". `*cursor` is what the next call asks for: the first row that did not
 * fit in `cap`, or one past the newest when the body held them all. The body's
 * `cursor` is that same number. `more` says a row is still waiting. `*lost`
 * says the ring had already overwritten rows the caller had not read. Returns
 * the bytes written, or 0 when `cap` cannot hold the envelope. The rows are
 * the encoded frames themselves, so nothing is parsed twice. */
size_t knot_web_rows(uint32_t since, char *out, size_t cap,
                     uint32_t *cursor, bool *lost);

/* Queue a question. False when one is already waiting: the loop has not taken
 * the first, and a second would be a question asked of a turn it did not start.
 * The bytes are copied locally. */
bool knot_web_ask(const char *text, size_t len);

/* The next question carries the JPEG already stored at `vision/inbox.jpg`.
 * Cleared when that question is taken or refused, so a later text question
 * does not inherit a picture. */
void knot_web_image(bool on);

/* The stop the `cancel` frame is, for the same caller. Silence when nothing is
 * open. */
void knot_web_cancel(void);

/* Hand a queued question or stop to the core. The loop calls it once a step: a
 * turn has one task, and a page is not that task. */
void knot_web_poll(void);

#endif
