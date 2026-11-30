#ifndef KNOT_IO_H
#define KNOT_IO_H

#include <stddef.h>

/* The bytes, one face at a time. `channel.h` decides which enabled faces may
 * speak and what goes out on them; this header is only the transport beneath
 * that decision, so a platform answers four calls and knows nothing about
 * sessions.
 *
 * Bytes read, 0 when nothing waits, -1 on error. The net face is the second one
 * a board supplies when it serves a socket; a build without one answers 0 and
 * discards, so the channel never learns which boards have a socket. */
long knot_io_read(char *buf, size_t cap);
long knot_io_read_net(char *buf, size_t cap);

/* One face alone, for the frames only that face should see - a peer's greeting,
 * say, that the cable has already carried. */
long knot_io_write_net(const char *buf, size_t len);

/* Every talking face, under one lock. A frame whose bytes interleaved with
 * another frame's is a line neither reader can parse, and two producers emit -
 * the loop and the console's own task - so the whole broadcast is one critical
 * section rather than one per face. */
long knot_io_write_all(const char *buf, size_t len);

#endif
