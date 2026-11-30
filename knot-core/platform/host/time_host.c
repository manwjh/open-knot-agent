#include "knot/time.h"

#include "host.h"

#include <time.h>

/* The machine's own clock, unless a suite pins one: an hour a test can read back
 * is an hour a test can check. */
static bool g_pinned;
static bool g_fixed = true;
static int64_t g_epoch;

/* A session boundary is measured from the end of one turn to the start of the
 * next, so a suite that cannot move this clock cannot reach the boundary without
 * waiting the interval out. The offset lets it jump instead. */
static uint32_t g_mono_off;

uint32_t knot_time_mono_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u)
         + g_mono_off;
}

bool knot_time_epoch(int64_t *out)
{
    if (!g_fixed)
        return false;

    int64_t now = g_pinned ? g_epoch : (int64_t)time(NULL);

    if (now <= 0)
        return false;
    if (out)
        *out = now;
    return true;
}

void knot_host_clock_set(int64_t epoch)
{
    g_pinned = true;
    g_fixed = true;
    g_epoch = epoch;
}

void knot_host_clock_none(bool on)
{
    g_fixed = !on;
}

/* Move the monotonic clock forward, which is how a suite reaches a silence
 * boundary without sitting through it. Absolute from boot, so a test never has
 * to unwind its own jumps. */
void knot_host_clock_skip(uint32_t ms)
{
    g_mono_off = ms;
}

/* A sequence of small gestures wants the clock to move forward from wherever
 * the last one left it; `skip` is the absolute jump. */
void knot_host_clock_advance(uint32_t ms)
{
    g_mono_off += ms;
}
