#ifndef KNOT_SESSION_H
#define KNOT_SESSION_H

#include <stdbool.h>
#include <stddef.h>

#include "knot/frame.h"

/* A message the core does not own: `get`, `set`, `reset`, and whatever else a
 * board decides to speak. The handler sees the frame before the core calls it
 * unknown, so the core never learns what a setting is, and a build without a
 * handler still has a working link. True means the handler answered. */
typedef bool (*knot_session_app_t)(const knot_frame_t *f);

void knot_session_on_app(knot_session_app_t handler);

/* Reads every face and feeds each whole line in. The loop calls it once a step;
 * an app that has to serve the link before the loop starts - to be provisioned,
 * say - calls it in its own wait. */
void knot_session_pump(void);

/* One frame out, written in a single call so a log line cannot split it. A
 * value too large for one line is refused rather than cut in two. */
void knot_session_emit(const char *t, const char *k, const char *id, const char *v);

/* A question that did not arrive on the cable - a page in a browser, a
 * transcription - and opens the same turn an `ask` frame opens. False when the
 * core is not ready, a turn is already open, a short sentence is still being
 * read, or the bytes are not a question. The words are copied, so they need
 * not outlive the call.
 *
 * Call it from the loop's own task: the core's turn state is not shared, and a
 * caller on another task would be a second writer to it. */
bool knot_session_ask(const char *text, size_t len);

/* The stop a `cancel` frame is, for the same caller. Silence when nothing is
 * open, because a button pressed twice is not a fault. */
void knot_session_cancel(void);

#endif
