#ifndef KNOT_SPEAKER_H
#define KNOT_SPEAKER_H

#include <stddef.h>
#include <stdint.h>

/* A speaker as a board has one: 16-bit mono PCM at one rate, accepted a piece
 * at a time and paced by the device rather than by the caller. It is the mirror
 * of `mic.h` - the same rate, the same frame - so the player above this header
 * knows neither how a board makes sound nor how many bits its own converter
 * has.
 *
 * The port is optional exactly as the microphone is: a build whose `open`
 * returns -1 has no speaker, and that one fact removes the row's playback ops,
 * the prompt line and the task.
 *
 * The three calls are safe to run beside `mic.h`'s three: a board is expected
 * to capture and to speak at once, and a backend that made those exclusive
 * would make the whole feature a mode. */

/* 0 when a speaker answered. `rate` is the sample rate in Hz; the backend
 * resamples nothing and quantises only to its own converter's width, which is
 * a fact of the device and not of the stream. */
int knot_speaker_open(uint32_t rate);

/* `samples` of 16-bit mono PCM, handed to the device. Blocks only as long as
 * the device's own buffer is full, so this call is the pacing of the whole
 * player: a file is read no faster than it is spoken. Returns the samples
 * accepted, or -1 when the device stopped answering. */
long knot_speaker_write(const int16_t *pcm, size_t samples);

/* Stops the device with whatever is queued discarded, and returns at once: a
 * stop must not wait out the audio it is cancelling. */
void knot_speaker_close(void);

#endif
