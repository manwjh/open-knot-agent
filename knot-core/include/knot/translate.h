#ifndef KNOT_TRANSLATE_H
#define KNOT_TRANSLATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The two-way conversation translator: the person's own language on one glass.
 *
 * One language is the person's, named by the `owner.lang` setting; the
 * other defaults to English and is replaced by ear when a speaker of another
 * language is heard. A sentence lands in the side its
 * language names - the person's own is A, anything else is B - and is
 * translated into the other. The A key opens the ear for one input and a
 * second press confirms all sentences gathered in it; this app may also use
 * VAD silence as its automatic confirmation policy. The B key toggles the
 * speaker: on speaks each translation, off stays silent; the B long press
 * closes the record and starts a fresh one. No turn, no memory, no tool
 * table - a translation is one joined input in, one translation out.
 *
 * The page is two zones: A on top, B under it, each holding one whole language
 * - its own sentences and the other side's translations into it. Entering the
 * page leaves the ear closed: the A key is what opens it. The socket stays
 * with intake, which delivers a sentence here while the page is listening. */

/* Where a sentence entered the page. A spoken sentence is ordinary text, a
 * typed one the mark; the glass draws the source line in the channel's ink. */
typedef enum {
    KNOT_TRANSLATE_VOICE = 0,
    KNOT_TRANSLATE_TEXT = 1
} knot_translate_source_t;

/* The most bytes one typed sentence may carry. A row's buffer is 240 bytes
 * with its terminator, and a sentence that does not fit is refused rather
 * than cut. */
#define KNOT_TRANSLATE_TEXT_MAX 239u

/* The two sides. A (0) is the person's own language; B (1) is the other. */
enum {
    KNOT_TRANSLATE_A = 0,
    KNOT_TRANSLATE_B = 1
};

/* Whether the app is the page. */
bool knot_translate_on(void);

/* The person's own language, named by the `owner.lang` setting. */
const char *knot_translate_lang_own(void);

/* The other language, the one being heard and translated into the person's
 * own. English by default; the recognizer replaces it with any other language
 * a speaker names. */
const char *knot_translate_lang_other(void);

/* Set the person's own language by name (letters and spaces), in RAM only.
 * It is seeded from `owner.lang` at start and named again at runtime, so it is
 * a page state rather than a setting. False when the name is not one a prompt
 * can carry. */
bool knot_translate_lang_own_set(const char *name);

/* Ask for the person's own language to be set, from a task that cannot touch
 * the shared page state without the lock. A web handler runs on its own stack,
 * so the name is taken into RAM under the lock the loop reads it under. False
 * when the name is refused or the page is closed. */
bool knot_translate_lang_own_request(const char *name);

/* Set the other language by name (letters and spaces), in RAM only. It is
 * whatever the recognizer heard; this is how the bench names it before a
 * session has heard one. The ear still fills it if it was left empty. */
bool knot_translate_lang_other_set(const char *name);

/* Enter and leave. Enter shows the page with the ear closed; a caller that
 * wants the last record back calls `knot_translate_resume` after it. Leave
 * drops a sentence that had not yet been answered and keeps the transcript on
 * the card. */
void knot_translate_start(void);
void knot_translate_stop(void);

/* Load the last record from the card - its language pair and its transcript -
 * so re-entering the page, or a reboot, resumes it. No-op when there is none. */
void knot_translate_resume(void);

/* Close the current record: archive it to the card, then clear the transcript
 * and start a fresh one. The B key's long press. */
void knot_translate_clear(void);

/* Drop what is in flight - the sentence on the wire, the queued sentence and
 * the partial being heard - and stay on the page. */
void knot_translate_interrupt(void);

/* The A key's input session. True while the ear is open for one input;
 * false once capture closes for confirmation (or the page is up but idle). */
bool knot_translate_listening(void);

/* Capture has closed and the recognizer's last text is still arriving. Intake
 * keeps this session aimed at translate until the poll queues the whole input. */
bool knot_translate_settling(void);

/* Open or confirm the input session. `on` opens the ear; `off` closes capture,
 * drains the recognizer and then queues the joined sentence for translation.
 * False when the microphone will not open or another sentence is in flight. */
bool knot_translate_input(bool on);

/* One recognition snapshot from intake, while listening or settling. A draft
 * replaces the unsettled suffix; a final settles it and the next sentence
 * appends. Neither submits: the app confirms the whole joined input through
 * the A key or its VAD policy. */
void knot_translate_hear(const char *text, size_t n, bool final);

/* One whole sentence from a text channel - a browser, the cable - rather than
 * the microphone. It joins the same one-at-a-time queue as speech. */
bool knot_translate_type(const char *text, size_t n);

/* Send the waiting sentence once the wire is free, and take the answer into
 * the transcript. Called from idle. Never blocks, never starts a turn. */
void knot_translate_poll(void);

/* One side's transcript, oldest first. */
int knot_translate_side_rows(int side);
size_t knot_translate_side_row(int side, int from_oldest, char *src,
                               size_t src_cap, char *dst, size_t dst_cap);
bool knot_translate_side_fault(int side, int from_oldest);
knot_translate_source_t knot_translate_side_source(int side, int from_oldest);

/* The global exchange number of one side's row, oldest first. The two sides
 * share one counter, so a zone can interleave its language's words - the
 * side's own sentences and the other side's translations - in the order the
 * exchanges happened rather than in two blocks. */
int knot_translate_side_seq(int side, int from_oldest);

/* The whole transcript, A block then B block, for the cable and the web page. */
int knot_translate_rows(void);
size_t knot_translate_row(int from_oldest, char *src, size_t src_cap,
                          char *dst, size_t dst_cap);
bool knot_translate_fault(int from_oldest);
knot_translate_source_t knot_translate_source(int from_oldest);

/* Which side the combined row at `from_oldest` belongs to. */
int knot_translate_side(int from_oldest);

/* The combined row's global exchange number. The combined view is A then B;
 * this number lets a web page restore chronological order. -1 when out of range. */
int knot_translate_seq(int from_oldest);

/* Which side is carrying the conversation right now: the side the last
 * sentence landed in. A face badges this side's header, so the glass always
 * names who is being heard without spending a word of its own. */
int knot_translate_active(void);

/* The B key: toggle the speaker. One press flips the global speaking switch
 * (the mouth `knot_mouth_speak()` names) between on and off; while it is on,
 * every translation that arrives is spoken back, and while it is off the page
 * stays silent. Returns the switch's new state. */
bool knot_translate_say_toggle(void);

/* The sentence still being said, empty when the room is quiet. */
size_t knot_translate_hearing(char *out, size_t cap);

/* The language zone for the live sentence. A when the recognizer has named
 * the person's own language; B while it is uncertain or names another one. */
int knot_translate_hearing_side(void);

#endif
