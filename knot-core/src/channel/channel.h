#ifndef KNOT_CHANNEL_H
#define KNOT_CHANNEL_H

#include <stddef.h>

/* The outside of the board: the faces a conversation arrives on.
 *
 * Up to two faces carry frames both ways - an optional cable and, once the
 * board serves one, a socket. They share one line buffer rather than one each,
 * because a line is the unit a frame is read in: half a frame from a cable
 * followed by the head of a frame from a socket is one line that means neither.
 * The first byte after a newline names the face that owns the buffer, and the
 * other face is not read until that line ends.
 *
 * Nothing here knows what a frame says. A line is bytes up to its newline and a
 * frame out is bytes already encoded, which is what lets this module be read on
 * its own: it decides which face may speak and what every face hears, and the
 * session above it decides what the words mean. */

/* A whole line, from whichever face carried it. */
typedef void (*knot_channel_line_t)(const char *line, size_t len);

void knot_channel_init(void);
void knot_channel_on_line(knot_channel_line_t handler);

/* Reads every face that may be read this step, and takes the buffer back from a
 * face that stopped mid-line. The loop calls it once a step. */
void knot_channel_pump(void);

/* One frame out, encoded once and written whole on every enabled face. `k` is
 * the channel the app opened rather than the face: a reader learns which
 * conversation a frame belongs to and never which carrier delivered it. A value
 * that will not fit one line is refused rather than cut in two. */
void knot_channel_frame(const char *t, const char *k, const char *id, const char *v);

#endif
