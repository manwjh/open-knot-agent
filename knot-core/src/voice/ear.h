#ifndef KNOT_EAR_H
#define KNOT_EAR_H

#include <stdbool.h>
#include <stddef.h>

/* Where a heard sentence goes, and whether an answer is spoken.
 *
 * The recorder, the player, the echo pairing and the one transcription session
 * are the pipeline: the room is faster than a turn, so those stay fixed. What
 * a sentence means is decided before the sentence arrives, and the decision is
 * this slot. Readers ask the slot. The cable, the chat key and a call are the
 * three writers, and a writer replaces the slot rather than leaving a second
 * policy for the next poll to consult.
 *
 * `KNOT_EAR_ABSENT` is a write, not a value a reader observes: it copies the
 * cable into the slot once (the key, when the key is down). It is not a
 * setting. A board that reboots into a room nobody is in stays quiet, because
 * a call's arming dies with the power and boot writes the cable again.
 *
 * keep — the take stays a file.
 * turn — the words become the next question.
 * path — the words are one line appended to a card path the caller named.
 */

enum {
    KNOT_EAR_ABSENT = 0,
    KNOT_EAR_KEEP,
    KNOT_EAR_TURN,
    KNOT_EAR_PATH
};

/* The longest path a call can name for a sentence's destination. */
#define KNOT_EAR_PATH_MAX 96u

/* Copy `asr.on` and `voice.speak` into the slots. Boot calls it once the table
 * is loaded; the first reader calls it if boot has not. */
void knot_ear_boot(void);

/* False when a path sink was asked for and the path will not take a line.
 * `KNOT_EAR_ABSENT` releases the call's hold. */
bool knot_ear_set(int sink, const char *path);

/* The chat key. Down saves the slot and writes a turn; up restores what the
 * key interrupted, or the cable when that was not a call. */
void knot_ear_key(bool down);

/* KEEP, TURN or PATH. */
int knot_ear_armed(void);

/* Whether the slot is one that needs the microphone open: a turn or a path, or
 * a `keep` a call asked for. The cable's `keep` with nobody listening is the
 * one state that does not. */
bool knot_ear_wants_mic(void);

const char *knot_ear_path(void);

/* "agent", "cable", "key", or "" when nothing is listening for words. */
const char *knot_ear_who(void);

/* Append one sentence. False unless the ear is a path and the line landed. */
bool knot_ear_keep_line(const char *text, size_t n);

/* Append one sentence to the named path, whatever the ear's current slot. A
 * live sentence's finish_text can arrive after a later `hear to=path` re-aimed
 * the ear, so the caller passes the path it pinned when the words were said. */
bool knot_ear_keep_line_to(const char *path, const char *text, size_t n);

/* The mouth. -1 copies `voice.speak` once. 0 is text alone. 1 speaks. */
void knot_mouth_set(int on);
bool knot_mouth_speak(void);

/* "agent" while a call holds the mouth, otherwise "". */
const char *knot_mouth_who(void);

#endif
