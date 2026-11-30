#ifndef KNOT_TRANSFORM_H
#define KNOT_TRANSFORM_H

#include <stdbool.h>
#include <stddef.h>

/* A request with no identity: words in, words out, no turn.
 *
 * The board has one model endpoint and, until this module, one way to ask it: a
 * turn, which carries the skills roster, the journal, the memory, the tool
 * table and the board's idea of who it is talking to. That is what an answer
 * needs and what a transformation does not. A translation is worse for it -
 * the board's history is noise in a sentence that must become another sentence -
 * and a fold of minutes is worse for it twice, because the prompt it costs is
 * prompt the minutes themselves could have used.
 *
 * So this is the same transport and the same stream with the identity left out:
 * the caller builds one JSON array of messages, the answer lands in the caller's
 * buffer, and nothing about it appears on the link. It owns no clock, no card
 * and no turn; `idle` advances it, and a tool inside a turn may advance it too,
 * which is the same rule every other wire user follows.
 *
 * One at a time. The wire is one request, so asking while a turn, a
 * transcription or an utterance holds it is refused with the reason in
 * `knot_transform_note`, not queued behind it. */

/* Ask. The fragment is copied, so the caller's buffer need not outlive the
 * call, and it must be one whole JSON array: half a message list is a different
 * question. False when it could not start; the note says why. */
bool knot_transform_ask(const char *messages, size_t len);

/* Advance it. Called from `idle`, and from a tool's own step when a turn is
 * waiting on the answer. Never blocks. */
void knot_transform_poll(void);

/* Whether a request is in flight. A caller that asked must poll until this is
 * false before it takes the verdict. */
bool knot_transform_busy(void);

/* The verdict: 0 while it runs, 1 when the words are in `out`, -1 when it
 * ended without them. Reading a finished verdict consumes it, so an answer
 * cannot be taken twice. */
int knot_transform_take(char *out, size_t cap, size_t *used);

/* Why the last start, wait or refusal ended as it did, empty before any. */
const char *knot_transform_note(void);

/* Drop a request that is in flight. The next ask starts from nothing. A
 * request that is not open is left alone. */
void knot_transform_cancel(void);

#endif
