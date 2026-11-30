#ifndef KNOT_VOICE_H
#define KNOT_VOICE_H

#include <stdbool.h>
#include <stddef.h>

/* Whether a committed answer is spoken.
 *
 * The request, the decode and the samples into the player live in `tts`, which
 * will speak for any caller. This module decides two things about a turn:
 * whether its answer is one of those blocks, and whether the turn already chose
 * its own words. `voice.speak` applies to the answer. Words a call chose, and a
 * direct request on the cable, speak either way.
 *
 * It owns neither the loop nor the network. The loop calls `knot_voice_say` at
 * commit and `knot_voice_poll` from idle. `README.md` beside this file is the
 * design.
 */

/* Speak the answer of a committed turn. False when there is nothing to say, no
 * speaker, or `voice.speak` is off: the text answer has already left, and a
 * voice that cannot be given is not a turn that failed.
 *
 * The words are copied onto the realtime socket, so the caller's buffer need
 * not outlive the call. Only what fits `KNOT_TTS_QUEUE_MAX` whole characters
 * is spoken; the log says how much was left. Audio starts at a complete
 * sentence, before the prose is marked finished.
 *
 * An answer replaces whatever was waiting, because it is the whole of what the
 * speaker should say next and a document being read out is not part of it. */
bool knot_voice_say(const char *text, size_t len);

/* Hand over words a call chose, and mark this turn's voice as decided: the loop
 * will not speak the answer as well. One block is in flight. The next is
 * submitted after that conversion finishes. `voice.speak` does not apply: a
 * call that asked for these words is not the automatic answer.
 *
 * False when the speech module refuses, including when a block is already in
 * flight. A refused call decides nothing. */
bool knot_voice_say_chosen(const char *text, size_t len);

/* Whether this turn chose its own words. Read once, at commit. */
bool knot_voice_chosen(void);

/* Forget the choice. Called at commit, once the flag has kept this turn's
 * words through the tool rounds. The next question may then interrupt them. */
void knot_voice_unchoose(void);

/* Replace whatever is queued and speak this text on the realtime socket.
 * `voice.speak` does not apply. */
bool knot_voice_say_stream(const char *text, size_t len);

/* The socket opened for this answer has gone idle before the prose was
 * finished. Clears the stream so the next feed can open another one. The
 * caller resends from the start of the answer. False when a stream is still
 * on the wire or still playing out. */
bool knot_voice_unstick(void);

/* The model is still writing this turn's answer. The first piece opens a
 * streaming utterance when the mouth is open and the socket is free; later
 * pieces append. Returns how many bytes were kept. 0 means this answer will
 * be spoken as one block at commit, or not at all. */
size_t knot_voice_feed(const char *text, size_t len);

/* A new model request. Drops a stream that belonged to the round before it
 * and lets the next answer try the socket again. */
void knot_voice_arm(void);

/* The prose is final and is `len` bytes of what was fed. True when that
 * stream will speak it. False when there is no stream, or the stream was
 * dropped because it no longer matches the prose: the caller then speaks
 * the block whole. */
bool knot_voice_finish(size_t len);

/* This prose is not the answer. A stream already opened is cancelled. */
void knot_voice_drop(void);

/* Whether the answer in flight is a streaming utterance. */
bool knot_voice_streaming(void);

/* Why the last TTS start stopped, empty when it did not. */
const char *knot_voice_last(void);

/* Drive the utterance. Called from the loop's `idle`, which is the one moment
 * no turn owns the wire. Never blocks: it lets `tts` advance the request and
 * the player, and drops an automatic answer if `voice.speak` was turned off
 * while it was still being said. */
void knot_voice_poll(void);

/* Give up the utterance in flight, if any: cancel the request, drop a partial
 * download and stop the answer file the player is reading. A file or a tone the
 * person asked to hear is not touched, because it is not this module's. */
void knot_voice_interrupt(void);

/* The same, and then stop whatever the speaker is doing. This is `voice stop`
 * and the button that means "be quiet": a file, a tone and an answer alike. */
void knot_voice_stop(void);

/* Whether the transport is carrying a speech request. The loop uses it to keep
 * the schedule and the background place lookup off the wire while an utterance
 * is being fetched. */
bool knot_voice_busy(void);

/* Half duplex, the listen side: opening the microphone stops the whole mouth,
 * so the two directions never run together. The synthesis of an answer not yet
 * sounding is cancelled as well as the samples already in the player, so an
 * answer in flight cannot speak on after the ear opens. This is the one place
 * the rule lives, and every page that arms the microphone - the chat key, the
 * translate page, a meeting - calls it first. */
void knot_voice_barge_in(void);

/* The listening direction's one intent: on stops the answer that is sounding
 * (the half-duplex rule, `knot_voice_barge_in`) and opens the microphone; off
 * closes it. It is the one entry the chat key, the translate page and a meeting
 * all open the ear through, so the rule cannot be missed by a new microphone
 * owner. Each app's own extras - where the ear goes, the resource claim, the
 * meeting's continuous mode - stay with the app, around this call. */
bool knot_voice_listen(bool on);

/* The one "the voice path is quiet" predicate: nothing sounding, nothing being
 * transcribed, nothing being fetched. A caller that must not take the wire
 * from a person - a silence seal, the settings probe - waits on this. */
bool knot_voice_quiet(void);

/* One line for `voice status`: the switch, the service's voice, and what the
 * current utterance is doing. Returns bytes written, not counting the
 * terminator. */
size_t knot_voice_status(char *out, size_t cap);

#endif
