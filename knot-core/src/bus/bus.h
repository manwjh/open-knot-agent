#ifndef KNOT_BUS_INTERNAL_H
#define KNOT_BUS_INTERNAL_H

#include "knot/bus.h"

/* The emit halves of the bus, for the modules that produce frames - the
 * channel (transport) and the wire/session (semantic). A subscriber only ever
 * sees the public header; these are the calls a producer makes.
 *
 * Both are called on the loop's task, after a frame has already been written
 * to the cable and the socket, so a reader that keeps a copy is never the
 * reason a frame did not reach a face. */
void knot_bus_event_emit(const char *t, const char *id,
                         const char *v, size_t len);
void knot_bus_stream_emit(const char *t, const char *id,
                          const char *line, size_t len);

#endif
