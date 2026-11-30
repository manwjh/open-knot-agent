#include "clock.h"

#include "knot/board.h"

#include "knot/time.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>

#define AT_KEY  "clock.at"    /* the last known moment, epoch seconds */
#define RAN_KEY "clock.ran"   /* oscillator seconds since the last correction */

static uint32_t g_ran_at_boot;   /* ran, as of this boot starting */
static uint32_t g_boot_ms;       /* mono at the moment above */

static uint32_t get_count(const char *key)
{
    char buf[16];
    int len = knot_board_kv()->get(key, buf, sizeof buf);

    if (len <= 0)
        return 0;

    buf[len] = '\0';
    return (uint32_t)strtoul(buf, NULL, 10);
}

static void put_count(const char *key, uint32_t value)
{
    char buf[16];

    snprintf(buf, sizeof buf, "%u", (unsigned)value);
    knot_board_kv()->set(key, buf);
}

static int64_t get_epoch(void)
{
    char buf[24];
    int len = knot_board_kv()->get(AT_KEY, buf, sizeof buf);

    if (len <= 0)
        return 0;

    buf[len] = '\0';
    return (int64_t)strtoll(buf, NULL, 10);
}

static void put_epoch(int64_t epoch)
{
    char buf[24];

    snprintf(buf, sizeof buf, "%lld", (long long)epoch);
    knot_board_kv()->set(AT_KEY, buf);
}

bool knot_clock_boot(void)
{
    int64_t kept = get_epoch();

    g_ran_at_boot = get_count(RAN_KEY);
    g_boot_ms = knot_time_mono_ms();

    if (kept <= 0)
        return false;

    struct timeval tv = { .tv_sec = (time_t)kept, .tv_usec = 0 };

    settimeofday(&tv, NULL);

    /* Judged by the same rule a server's answer is held to, so whatever the store
     * happened to hold either passes it or costs a packet rather than a wrong
     * date. */
    return knot_time_epoch(NULL);
}

uint32_t knot_clock_ran_s(void)
{
    return g_ran_at_boot + (knot_time_mono_ms() - g_boot_ms) / 1000u;
}

void knot_clock_persist(void)
{
    int64_t now;

    if (!knot_time_epoch(&now))
        return;

    put_epoch(now);
    put_count(RAN_KEY, knot_clock_ran_s());
}

void knot_clock_keep(void)
{
    int64_t now;

    if (!knot_time_epoch(&now))
        return;

    /* The drift starts again from the moment a server confirmed it, so both
     * numbers are written here rather than re-reading the counter: the moment is
     * the confirmed one and the count behind it is zero. */
    g_ran_at_boot = 0;
    g_boot_ms = knot_time_mono_ms();
    put_epoch(now);
    put_count(RAN_KEY, 0);
}
