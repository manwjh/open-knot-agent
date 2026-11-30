#ifndef KNOT_LOG_H
#define KNOT_LOG_H

#include <stddef.h>

enum { KNOT_LOG_ERROR, KNOT_LOG_WARN, KNOT_LOG_INFO, KNOT_LOG_DEBUG };

/* The format is checked by the compiler: a `%s` given the wrong argument is a
 * panic on the board, and the call site is the only place it can be caught. */
void knot_log(int level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* A second reader of every line the core writes - the panel, when there is one.
 * `text` is the message as it was written, one line, without the prefix the
 * cable carries; the sink is called before the line reaches the cable, so the
 * screen never lags the port. NULL until something subscribes. */
typedef void (*knot_log_sink_t)(int level, const char *text, size_t len);

void knot_log_sink(knot_log_sink_t sink);

/* The same sink, for a port that has lines of its own to offer it: the radio and
 * the card stack log through their own macros, and a screen that showed only the
 * core's lines would miss the half of a boot that spends its time in them. A
 * line the core itself wrote never comes back here - it already went to the sink
 * - so the two paths cannot double a line. */
void knot_log_feed(int level, const char *text, size_t len);

/* A second subscriber, with a different job: the sink above shows a line until
 * the next one pushes it off, and a board that restarts on its own leaves nobody
 * to read that screen. A recorder keeps the account on a medium that survives
 * the reset. Both paths reach it - the core's own lines and the drivers' - since
 * a record with a hole in it cannot be read as a sequence. NULL until something
 * subscribes. */
void knot_log_record(knot_log_sink_t sink);

#endif
