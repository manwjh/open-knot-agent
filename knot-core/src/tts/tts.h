#ifndef KNOT_TTS_H
#define KNOT_TTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/fail.h"

/* Speech, as a thing a caller can ask for.
 *
 * The module owns the request, the decode and the playback. It does not own
 * the turn: a committed answer, a document read out and a cable command are
 * three callers of the same queue. `voice.speak` is the caller's decision
 * about the answer, and this module does not read it.
 *
 * One utterance is owned at a time, in one of two modes.
 *
 * Whole: one block, up to `KNOT_TTS_QUEUE_MAX` bytes, posted once to
 * `POST /v1/tools/tts`. The caller's buffer is free when `knot_tts_say`
 * returns.
 *
 * Stream: `knot_tts_feed` takes the text as it arrives and `knot_tts_finish`
 * says the prose is final. The wire is one WebSocket on the same path:
 * `text` events, then `finish_text`. A complete sentence starts binary PCM
 * before `finish_text`. The service sends that PCM at playback speed, and
 * the next frame is read only while the samples not yet played still fit
 * the speaker's cushion. The socket is refused when another session holds it.
 *
 * The next utterance waits until `knot_tts_busy` is false and
 * `knot_tts_waiting` is 0. A failure leaves the reason in `knot_tts_last`
 * and frees the block the same way. The audio is 24 kHz mono PCM. The
 * speaker opens after 400 ms of samples. `voice.save` may also write those
 * same samples to the card; a card that refuses does not stop the voice.
 *
 * `README.md` beside this file is the design.
 */

/* Accept one block. The words are copied, so the caller's buffer need not
 * outlive the call. False when there is nothing to say, no speaker, no
 * `tools.base`, or this module still owns a block - queued, on the wire, or
 * playing out. Only what fits `KNOT_TTS_QUEUE_MAX` whole characters is
 * spoken. */
bool knot_tts_say(const char *text, size_t len);

/* Append one piece of a streaming utterance. The first piece opens the
 * socket. Returns how many bytes were kept. 0 when this utterance cannot
 * stream: no speaker, no `tools.base`, the socket is already taken, or a
 * block is already owned some other way. A later piece returns 0 once
 * `knot_tts_finish` has been asked, or when the queue cannot take a whole
 * character. */
size_t knot_tts_feed(const char *text, size_t len);

/* The prose is final and is `keep` bytes of what `feed` accepted, counting
 * from the start. Bytes past `keep` that have not been sent are dropped.
 * False when this is not a stream, or when `keep` is past what was already
 * sent or past what was accepted: the stream is cancelled and the caller
 * speaks the block the whole way instead. */
bool knot_tts_finish(size_t keep);

/* Drop this module's request and the samples not yet played. A request or a
 * live stream another module owns is not touched. The block is free. */
void knot_tts_cancel(void);

/* One step. Never blocks. Starts a queued block when the wire is free, feeds
 * the player from samples already held even when no new byte arrived, and
 * writes a bounded piece of the optional WAV. */
void knot_tts_poll(void);

/* Whether a dedicated task is draining this module; the loop and voice then
 * leave `knot_tts_poll` to it. False on the host, where the test calls poll. */
bool knot_tts_task_on(void);

/* Start the audio drain task. On the board it must outrank the loop: a camera
 * capture or a card transaction must not stop the speaker's next PCM slice. */
int knot_tts_start_task(void);

/* Whether a speech request currently holds the wire. */
bool knot_tts_busy(void);

/* 1 while a block is held with no request on the wire: queued before its
 * request starts, or finishing after the body ended. With `knot_tts_busy` false
 * and the speaker quiet, 0 is the signal to submit the next block. */
size_t knot_tts_waiting(void);

/* Why the last start or decode stopped, empty after a clean block. */
const char *knot_tts_last(void);

/* The last answer's failure, classified as a `knot_fail_t`. */
knot_fail_t knot_tts_fail(void);

/* Milliseconds on the monotonic clock when the response completed, or 0. */
uint32_t knot_tts_response_ms(void);

/* One line: the codec, what this utterance is doing, or the configured voice. */
size_t knot_tts_status(char *out, size_t cap);

#endif
