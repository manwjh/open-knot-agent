#ifndef KNOT_INTAKE_H
#define KNOT_INTAKE_H

#include <stdbool.h>
#include <stddef.h>

/* The one transcription session between turns.
 *
 * ASR streams audio and returns words. This file owns the recorder
 * subscription and decides where those words go: the next question, a path the
 * call named, or the open meeting. A tool that asked for a file keeps its own
 * session, and this poll leaves it alone while it is busy.
 *
 * The loop calls `knot_intake_poll` from idle, after `knot_asr_poll` has moved
 * whatever session is already open. A live session stays up across sentences.
 * An app may confirm explicitly, or use VAD silence as its own automatic
 * confirmation policy. While the speaker is playing, the upload waits.
 */

void knot_intake_poll(void);

/* End the current live upload, keep every settled sentence and the last draft,
 * and ask once the recognizer has closed. Safe to call from the key task. */
void knot_intake_confirm(void);

/* Abandon the current round and its words instead of confirming them. Safe to
 * call from the key task; the loop owns the actual session teardown. */
void knot_intake_cancel(void);

/* Reset the VAD gate for a new input round: the held-speech flag and the quiet
 * clock belong to the round that set them. An app calls this the moment it
 * opens the ear, so a round never inherits the previous one's gate. */
void knot_intake_reset(void);

/* One card file, as its own question. The cable's `voice asr` does not use
 * this: that call is already inside a turn and wants the words back. False
 * when a turn owns the core, the speaker is on, or the file cannot be read.
 * `knot_asr_note` says which. */
bool knot_intake_file(const char *path);

/* The turn sink: fold the settled draft into the joined words and hand them
 * over as a question (or a drawing), then close the A-key chat if it owns
 * them. The turn owner's `commit`. */
bool knot_turn_commit(bool confirmed);

/* The `asr:` line of `voice status`: whether transcription is armed, who armed
 * it, and what the session underneath is doing. */
size_t knot_intake_status(char *out, size_t cap);

#endif
