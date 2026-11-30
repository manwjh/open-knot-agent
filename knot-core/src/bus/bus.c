#include "bus.h"

#include "knot/config.h"
#include "knot/frame.h"

#include <stddef.h>

/* The frame bus, and nothing else: two fixed tables of function pointers and
 * the four verbs that touch them. A frame is produced once and handed to every
 * reader here; this file decides who hears it and in what shape, and knows
 * nothing of what the frame says.
 *
 * Both tables live in `.bss` and are never allocated, so a board's RAM cost is
 * the slot counts in `config.h` times a pointer, and a frame never touches the
 * heap. The counts are a shape decision: a board that serves a page, a log and
 * a second screen out of one core is what the stream table is sized for. */

/* One slot per reader, newest first is not a thing - order is registration
 * order, and every reader hears every frame, so no reader can starve another.
 * A reader that drops a frame it does not want is the reader's business. */
static knot_bus_event_t  g_event[KNOT_BUS_EVENT_SLOTS];
static knot_bus_stream_t g_stream[KNOT_BUS_STREAM_SLOTS];

int knot_bus_event_subscribe(knot_bus_event_t sink)
{
    if (!sink)
        return -1;

    for (unsigned i = 0; i < KNOT_BUS_EVENT_SLOTS; i++) {
        if (g_event[i])
            continue;
        g_event[i] = sink;
        return (int)i;
    }
    return -1;
}

void knot_bus_event_unsubscribe(int slot)
{
    if (slot < 0 || (unsigned)slot >= KNOT_BUS_EVENT_SLOTS)
        return;
    g_event[slot] = NULL;
}

int knot_bus_stream_subscribe(knot_bus_stream_t sink)
{
    if (!sink)
        return -1;

    for (unsigned i = 0; i < KNOT_BUS_STREAM_SLOTS; i++) {
        if (g_stream[i])
            continue;
        g_stream[i] = sink;
        return (int)i;
    }
    return -1;
}

void knot_bus_stream_unsubscribe(int slot)
{
    if (slot < 0 || (unsigned)slot >= KNOT_BUS_STREAM_SLOTS)
        return;
    g_stream[slot] = NULL;
}

void knot_bus_event_emit(const char *t, const char *id,
                         const char *v, size_t len)
{
    for (unsigned i = 0; i < KNOT_BUS_EVENT_SLOTS; i++) {
        if (g_event[i])
            g_event[i](t, id, v, len);
    }
}

void knot_bus_stream_emit(const char *t, const char *id,
                          const char *line, size_t len)
{
    for (unsigned i = 0; i < KNOT_BUS_STREAM_SLOTS; i++) {
        if (g_stream[i])
            g_stream[i](t, id, line, len);
    }
}
