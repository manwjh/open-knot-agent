#include "tts/tts.h"

#include "knot/tts.h"

#include <stdio.h>

/* A build that turned the speech path off. Nothing is requested and nothing
 * is queued; a caller is told so in one line rather than by a silent refusal. */

static const char WHY[] = "this build has no speech path";

bool knot_tts_say(const char *text, size_t len)
{
    (void)text;
    (void)len;
    return false;
}

size_t knot_tts_feed(const char *text, size_t len)
{
    (void)text;
    (void)len;
    return 0;
}

bool knot_tts_finish(size_t keep)
{
    (void)keep;
    return false;
}

void knot_tts_cancel(void)
{
}

void knot_tts_poll(void)
{
}

/* No path, so no task drains it: the caller keeps calling `poll`, which is the
 * no-op above. */
bool knot_tts_task_on(void)
{
    return false;
}

bool knot_tts_busy(void)
{
    return false;
}

size_t knot_tts_waiting(void)
{
    return 0;
}

const char *knot_tts_last(void)
{
    return WHY;
}

knot_fail_t knot_tts_fail(void)
{
    return KNOT_FAIL_MODEL;
}

uint32_t knot_tts_response_ms(void)
{
    return 0;
}

size_t knot_tts_status(char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;

    return (size_t)snprintf(out, cap, "off (this build has no speech path)");
}

unsigned knot_tts_trace_read(uint32_t since, knot_tts_trace_t *out, unsigned cap,
                             uint32_t *cursor, bool *lost)
{
    (void)out;
    (void)cap;
    if (cursor)
        *cursor = since;
    if (lost)
        *lost = false;
    return 0;
}
