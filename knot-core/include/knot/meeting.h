#ifndef KNOT_MEETING_H
#define KNOT_MEETING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A meeting: the microphone's words, kept as they arrive.
 *
 * This is the first thing on the board that outlives a turn and belongs to a
 * person rather than to the board's own configuration. A turn is over in a
 * sentence; a meeting runs for an hour, is opened and closed by hand, and has a
 * reader - the person in the room - from the moment it starts.
 *
 * It owns no audio path and no transport. The recorder already closes a take
 * and the one transcription session already exists; intake opens it while a
 * meeting is the place the words go. What this module adds is the
 * *destination*: each sentence is written beside the meeting rather than
 * handed to a turn, because a board that answered every sentence of a meeting
 * out loud would be a participant and not a recorder.
 *
 * The words arrive on the realtime socket. One meeting is one continuous take
 * on the persistent PCM session, independent of VAD silence. Frames are
 * appended as they arrive; the first non-final commit starts the gateway's
 * engine, which segments the stream on its own clock (about one second now)
 * and streams a `text` snapshot of the current sentence plus a
 * `finish_text` when one settles. Each settled sentence is written as a line
 * at once; stopping the meeting sends the final commit, flushes the tail and
 * writes any draft that never settled.
 *
 * One live meeting is one continuous take, written as a line per settled
 * sentence; a sentence longer than its buffer is flushed in bounded chunks. One
 * line is one file, written whole, so the record has no length of its own to be
 * cut at; the folder is bounded by the card. A meeting without a realtime
 * socket leaves its continuous takes as files; it has no transcription.
 * Nothing is appended after the fact:
 * `ls` on the meeting's
 * folder is the transcript in the order it was spoken. A take's own name
 * carries the clock; a live line is named when it is written.
 *
 * Where it lives: `/voice/meet/<date>/<time>/`, one `.txt` per flushed line
 * (a continuous take's line is flushed in bounded chunks), and
 * `/voice/meet/state` holding the folder name or nothing. The state file is the
 * truth across a reboot: a meeting whose file survives is still open, and one
 * whose file is empty is over. It sits under `voice/` because it is the record
 * of what the microphone heard, next to the takes it came from.
 *
 * A meeting leaves no history behind. Ending it asks the model once for a short
 * summary, shown on the page, and then the folder and its state file are
 * removed from the card. There is no index, no clue and no search. */

/* Whether a meeting is open (recording). */
bool knot_meeting_on(void);

/* True when a meeting is paused: the folder and its state file stay, the wire
 * and the microphone are free, and a resume reopens the same folder. A pause
 * is what leaving the page does, and what B short does on an open meeting. */
bool knot_meeting_paused(void);

/* True after close, while a live session is still delivering its last words.
 * Intake does not open another session during that wait. */
bool knot_meeting_settling(void);

/* Open one under the wall clock, and arm the microphone. False when the clock
 * is not set - a folder named for a time nobody knows is a folder a person
 * cannot find - when the card cannot hold the tree, or when one is already
 * open. `out` receives the folder. */
bool knot_meeting_open(char *out, size_t cap, size_t *used);

/* Close it: the state file is emptied, the last take on the card stays there
 * long enough to be summarized, the model is asked for a one-screen summary
 * that the page shows, and then the folder is removed. The microphone is left
 * as the person left it. */
void knot_meeting_close(void);

/* Pause it, for leaving the page or for B short: the wire is closed the same
 * way a close closes it, but the state file, the folder and the section count
 * all stay. Re-entering the page resumes it. */
void knot_meeting_pause(void);

/* Read the state file and reopen the folder it names. Re-entering the meeting
 * page resumes one a leave paused; a meeting left over from a power cut resumes
 * the same way when its page is entered. True when a meeting is now open. */
bool knot_meeting_resume(void);

/* One step, from `idle`: write the words of a take that answered, finish a
 * closing live meeting once its last session is gone, and advance the summary
 * request a closed meeting left behind. Settled live sentences are written as
 * they arrive; a draft that never settled is written from `knot_meeting_heard`.
 * It never opens a session and never starts a turn. Intake does the offering. */
void knot_meeting_poll(void);

/* The session's words, from intake. A live meeting takes the draft snapshots
 * for its open line and writes each settled sentence as a line; a take file
 * takes the finals. */
void knot_meeting_hear(const char *text, size_t n, bool final);
/* One completed chunk of a PCM live stream. It appends to the open line
 * without replacing what came before, because a stream is one take made of
 * several service items. */
void knot_meeting_chunk(const char *text, size_t n);

/* The session ended. A live utterance writes its line here; a take file then
 * has a line to write on the next poll. */
void knot_meeting_heard(int status, const char *note);

/* A take is at the service. False when a line is still waiting to be written
 * or one take is already in flight: the caller tries again next idle step.
 * `unoffer` takes the offer back when the open was refused and the answer has
 * not already arrived. */
bool knot_meeting_offer(const char *take);
void knot_meeting_unoffer(void);

/* Write one take's words into the meeting. `ok` false writes the line the
 * failure deserves instead of pretending the silence was speech. Exposed so a
 * suite can hold the file's shape without a microphone. */
bool knot_meeting_keep(const char *take, const char *words, size_t len, bool ok);

/* The folder, or empty when no meeting is open. */
const char *knot_meeting_where(void);

/* One line for `voice status`. */
size_t knot_meeting_status(char *out, size_t cap);

/* ---- the summary a close leaves on the page ------------------------------
 *
 * Ending a meeting (long B) asks the model once for a professional summary of
 * the transcript, in the transcript's language, short enough for one screen.
 * While the request is in flight the page shows a placeholder; once it lands
 * the page shows the summary, and the meeting's folder is removed from the
 * card. A failure shows a one-line note instead, and the folder is still
 * removed. Nothing is written to disk. */

/* True while the end-of-meeting summary request is in flight. */
bool knot_meeting_summarizing(void);

/* True when the summary (or its failure note) is ready to draw. */
bool knot_meeting_summary_ready(void);

/* The summary text, or the failure note, cut to a whole character. Returns
 * bytes written, 0 when there is nothing to show. */
size_t knot_meeting_summary_text(char *out, size_t cap);

/* True while the meeting is over and its closing summary is owed or shown: the
 * "ended" state the page renders as its own screen. Distinct from idle (never
 * started) and paused (folder kept, nothing to summarize). */
bool knot_meeting_ended(void);

/* ---- the page's window ---------------------------------------------------
 *
 * What the meeting page draws. The rows are the lines kept since this boot,
 * oldest first, and the live line is the one still open. A closed folder keeps
 * its rows on the page until the next meeting clears them, so a stop does not
 * take the minutes off the glass; the card holds the rest. */
int knot_meeting_rows(void);
size_t knot_meeting_row(int from_oldest, char *out, size_t cap);
/* The number the row at the same index carries, newer rows higher, or zero
 * when there is no such row. A reader that polls the window follows these
 * numbers to append only what it has not drawn yet. */
uint32_t knot_meeting_row_seq(int from_oldest);
size_t knot_meeting_live(char *out, size_t cap);

#endif
