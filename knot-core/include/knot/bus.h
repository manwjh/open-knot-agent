#ifndef KNOT_BUS_H
#define KNOT_BUS_H

#include <stddef.h>

/* The frame bus: the one door every frame leaves through, for a reader that is
 * not a carrier.
 *
 * A conversation is a stream of frames. Two different readers want them in two
 * different shapes, and until now the core answered each with its own
 * hardwired call: the panel was fed from the emit that carries a turn, and a
 * page in a browser was fed through one observer slot beside the cable. Both
 * were single-slot, and the first was a direct call into the view from inside
 * the wire, which is why a second screen or a second web page could not be
 * added without touching the core.
 *
 * The bus is the seam. It carries two streams, and either may have more than
 * one subscriber:
 *
 *   semantic events   a decoded frame `(t, id, v, len)` with its whole value,
 *                     before any chunking. This is what a reader that wants a
 *                     complete answer subscribes to - a screen that draws the
 *                     conversation, a log that stores a turn's words. A `delta`
 *                     arrives here as the full fragment, never as the chunks the
 *                     transport split it into.
 *
 *   transport stream  an encoded frame `(t, id, line, len)` as it was written
 *                     to the wire, newline included, one subscription per
 *                     chunk. This is what a reader that replays the wire
 *                     subscribes to - a web page's ring, a second protocol that
 *                     mirrors the cable. It is the same bytes the cable and the
 *                     socket already hear.
 *
 * A subscriber is one function pointer in a fixed table, so the bus allocates
 * nothing and its RAM is a compile-time decision (`KNOT_BUS_*_SLOTS`). The
 * slot a subscription returns is the handle an unsubscribe names; -1 means the
 * table was full, which a build answers at boot rather than at the first frame.
 *
 * Subscribers run on the task that emits - the loop's - and must not block, and
 * must not re-enter the bus: what a reader does with a frame is its own
 * business, and the emit waits for none of it.
 */

/* A decoded frame, whole: the type, the turn it belongs to (empty when it
 * belongs to none), and the complete value, never chunked. */
typedef void (*knot_bus_event_t)(const char *t, const char *id,
                                 const char *v, size_t len);

/* An encoded frame, as written to the wire: the type, the turn, and the bytes
 * (newline included). One call per transport chunk. */
typedef void (*knot_bus_stream_t)(const char *t, const char *id,
                                  const char *line, size_t len);

/* Adds a reader of the semantic stream. Returns its slot, or -1 when the table
 * is full. `sink` NULL is refused. */
int  knot_bus_event_subscribe(knot_bus_event_t sink);

/* Removes a reader by the slot `knot_bus_event_subscribe` returned. Idempotent:
 * a slot already empty, or an out-of-range slot, is silence. */
void knot_bus_event_unsubscribe(int slot);

/* Adds a reader of the transport stream. Returns its slot, or -1 when the table
 * is full. */
int  knot_bus_stream_subscribe(knot_bus_stream_t sink);

/* Removes a transport reader, the same way. */
void knot_bus_stream_unsubscribe(int slot);

#endif
