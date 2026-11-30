#ifndef KNOT_MIC_H
#define KNOT_MIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A microphone as a board has one: 16-bit mono PCM at one rate, read a frame at
 * a time. A PDM microphone and an I2S one answer the same three calls, so the
 * recorder above this header knows neither, and a host file of samples is a
 * third backend with nothing to add.
 *
 * The port is optional in the way the panel is: a build whose `open` returns -1
 * has no microphone, and that one fact removes the row, the prompt line and the
 * task. Nothing else branches on a microphone existing. */

/* 0 when a microphone answered. `rate` is the sample rate in Hz; the port is
 * expected to deliver exactly that rate and to convert nothing else. */
int knot_mic_open(uint32_t rate);

/* Whether a microphone answers, with nothing left open and nothing said: the
 * boot asks so a board that cannot hear never offers the row, and only the open
 * that starts listening writes the line about how it is wired. */
bool knot_mic_probe(uint32_t rate);

/* Frames read into `out`: a positive count, 0 when nothing is ready yet, -1 on
 * a read error or at the end of a host feed. A short read is a short read; the
 * recorder carries the remainder into the next call. */
long knot_mic_read(int16_t *out, size_t frames);

void knot_mic_close(void);

#endif
