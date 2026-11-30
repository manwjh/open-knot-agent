#include "knot/log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static const char *NAMES[] = { "E", "W", "I", "D" };
static knot_log_sink_t g_sink;

void knot_log_sink(knot_log_sink_t sink)
{
    g_sink = sink;
}

static int threshold(void)
{
    static int level = -1;

    if (level < 0) {
        const char *want = getenv("KNOT_LOG");
        level = want ? atoi(want) : KNOT_LOG_WARN;
    }
    return level;
}

void knot_log(int level, const char *fmt, ...)
{
    char msg[200];

    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);

    if (n < 0)
        return;

    /* The cable keeps its own level - a serial reader is welcome to be quiet -
     * and the screen reads the message rather than the prefix a person gets. A
     * quiet port is still a readable panel, so the sink comes first. */
    if (g_sink)
        g_sink(level, msg, (size_t)n < sizeof msg - 1 ? (size_t)n : sizeof msg - 1);

    if (level > threshold())
        return;

    fprintf(stderr, "[knot %s] %s\n", NAMES[level & 3], msg);
}

/* Nothing on a host has lines of its own to offer - there is no driver stack -
 * but the symbol is part of the port, and a suite may want to pretend. */
void knot_log_feed(int level, const char *text, size_t len)
{
    if (g_sink)
        g_sink(level, text, len);
}

/* A recorder is a board's copy of the log, not a suite's: nothing on a host asks
 * for one, so the hook is here to keep the port complete and stays unused. */
void knot_log_record(knot_log_sink_t sink)
{
    (void)sink;
}
