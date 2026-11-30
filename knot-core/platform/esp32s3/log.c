#include "knot/log.h"

#include <stdarg.h>
#include <stdio.h>

#include "esp_log.h"

/* One tag for the core: the board's own tags sit beside it, and a serial reader
 * can tell the two apart by the letter that follows the level.
 *
 * A message is formatted here because the serial port needs a whole line: it
 * holds the cable from the first piece until the newline, so a caller that leaves
 * the newline off would hold it forever. */
static const char TAG[] = "knot";
static knot_log_sink_t g_sink;
static knot_log_sink_t g_record;
static int g_own;              /* a core line is inside the cable write right now */

void knot_log_sink(knot_log_sink_t sink)
{
    g_sink = sink;
}

void knot_log_record(knot_log_sink_t sink)
{
    g_record = sink;
}

/* The recorder runs beside the screen rather than behind it: a boot that has to
 * be explained afterwards is read from the file, and a line the display would
 * have filtered by level is still a fact about the boot. */
static void record(int level, const char *text, size_t len)
{
    if (g_own || !g_record)
        return;

    g_record(level, text, len);
}

void knot_log_feed(int level, const char *text, size_t len)
{
    if (g_own)
        return;

    if (g_sink)
        g_sink(level, text, len);
    record(level, text, len);
}

void knot_log(int level, const char *fmt, ...)
{
    esp_log_level_t mapped = ESP_LOG_INFO;

    switch (level) {
    case KNOT_LOG_ERROR: mapped = ESP_LOG_ERROR; break;
    case KNOT_LOG_WARN:  mapped = ESP_LOG_WARN;  break;
    case KNOT_LOG_INFO:  mapped = ESP_LOG_INFO;  break;
    default:             mapped = ESP_LOG_DEBUG; break;
    }

    char msg[200];

    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(msg, sizeof msg - 1, fmt, ap);
    va_end(ap);

    if (n < 0)
        return;

    size_t len = (size_t)n < sizeof msg - 2 ? (size_t)n : sizeof msg - 2;

    if (len == 0 || msg[len - 1] != '\n')
        msg[len++] = '\n';

    /* The newline replaces the terminator vsnprintf wrote, so the message ends
     * where the caller stops reading only if it is terminated again: without
     * this the format reads on through the caller's stack until a zero byte,
     * and a fresh task's stack is all fill. */
    msg[len] = '\0';

    /* The screen first, and without the prefix: it has no room for a clock it
     * shows in its own header, and a person reading it wants the words. */
    if (g_sink)
        g_sink(level, msg, len);
    record(level, msg, len);

    /* The drivers' own lines come back through the cable write below, and they
     * must not be mistaken for this one. The counter is exact because the write
     * is synchronous: what it emits is emitted before it returns. */
    g_own++;
    esp_log_write(mapped, TAG, "%s", msg);
    g_own--;
}
