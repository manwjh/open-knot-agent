#ifndef KNOT_AGENTLOG_H
#define KNOT_AGENTLOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The core's own log, kept for the web page.
 *
 * The panel is the conversation now, so a person reading the process has one
 * reader left: the module log on the page. This is the board's ring for it,
 * fed by the port's log sink - every line the cable carries, the core's and the
 * drivers' alike.
 *
 * A line is one row of that page, so it is capped and copied; the sink runs on
 * whichever task wrote it, and the reader runs on the HTTP task. The row keeps
 * the moment it was written, because the page draws one stream now: without a
 * clock, a line from the socket cannot be placed against a line from the
 * speaker. */

#define KNOT_AGENTLOG_LINE 320u
#define KNOT_AGENTLOG_TAG  24u

typedef struct {
    uint32_t seq;
    uint32_t ms;                  /* when it was written, since boot */
    uint32_t epoch;               /* wall seconds, 0 until the clock is set */
    int level;
    char tag[KNOT_AGENTLOG_TAG];  /* `camera`, `view`, ..., or `knot` */
    char text[KNOT_AGENTLOG_LINE];
} knot_agentlog_t;

/* The tag in front of a line's colon, lowercased. Returns false when the line
 * has none; the reader then uses `knot`, so every line has a module name. One
 * parser for the live ring and the boot log keeps the two pages identical. */
bool k10_log_tag(const char *text, size_t len, char *out, size_t cap);

/* Subscribe the core's log. Call once, before the boot writes a line: a hook
 * installed afterwards begins the account with its second half. */
void k10_agentlog_start(void);

/* The lines after `since`, oldest first. `cursor` is the last sequence number
 * this read covers and `lost` says the ring lapped the caller. */
unsigned k10_agentlog_read(uint32_t since, knot_agentlog_t *out, unsigned cap,
                           uint32_t *cursor, bool *lost);

#endif
