#include "knot_internal.h"

#include "knot/settings.h"

#include <stdio.h>

/* The clock, and the zone an hour should be read in. Both are arithmetic rather
 * than a lookup: a board carries no timezone table, and a wrong local hour is
 * worse than a stated UTC one. */

/* Days since 1970-01-01 to a civil date, by the era arithmetic of Howard
 * Hinnant's calendar algorithms. Written out rather than borrowed from libc:
 * `localtime` reads a timezone table a board does not carry, and `gmtime` is
 * the one conversion in which a leap year bug is silent for four years. */
static void civil_from_days(int64_t days, int *year, unsigned *month, unsigned *day)
{
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;

    *day = doy - (153 * mp + 2) / 5 + 1;
    *month = mp < 10 ? mp + 3 : mp - 9;
    *year = (int)(yoe + era * 400) + (*month <= 2 ? 1 : 0);
}

size_t knot_time_iso(int64_t epoch, bool with_offset, int offset_min, char *out,
                     size_t cap)
{
    int64_t local = epoch + (int64_t)offset_min * 60;
    int64_t days = local / 86400;
    int64_t secs = local % 86400;

    if (secs < 0) {                 /* an offset can carry the clock backwards */
        secs += 86400;
        days--;
    }

    int year;
    unsigned month, day;

    civil_from_days(days, &year, &month, &day);

    int hh = (int)(secs / 3600);
    int mm = (int)(secs / 60 % 60);
    int ss = (int)(secs % 60);

    if (!with_offset)
        return (size_t)snprintf(out, cap, "%04d-%02u-%02uT%02d:%02d:%02dZ",
                                year, month, day, hh, mm, ss);

    int off = offset_min;
    char sign = off < 0 ? '-' : '+';

    if (off < 0)
        off = -off;

    return (size_t)snprintf(out, cap, "%04d-%02u-%02uT%02d:%02d:%02d%c%02d:%02d",
                            year, month, day, hh, mm, ss, sign, off / 60, off % 60);
}

/* The day, which is what a turn's date is worth: an hour is noise on a board
 * that answers while a person waits. */
size_t knot_time_date(int64_t epoch, int offset_min, char *out, size_t cap)
{
    int64_t local = epoch + (int64_t)offset_min * 60;
    int64_t days = local / 86400;

    if (local % 86400 < 0)          /* an offset can carry the clock backwards */
        days--;

    int year;
    unsigned month, day;

    civil_from_days(days, &year, &month, &day);

    return (size_t)snprintf(out, cap, "%04d-%02u-%02u", year, month, day);
}

/* A zone someone set is the only zone the board has: it carries no timezone
 * table and no place lookup, so nothing is inferred from the city or the
 * network. With nothing set, the board's own default (+08, the side of the
 * world it ships for) keeps the clock sensible without claiming a fix.
 *
 * `known` says whether that order found an answer at all. Zero minutes is a
 * real zone (London in winter) and a fallback is not, and a screen that shows
 * the second as the first is showing a wrong local hour with confidence. */
static bool zone_minutes(int *minutes)
{
    if (knot_settings_utc_offset(minutes))
        return true;

    /* A board nobody gave a zone to still keeps a sensible clock: the person
     * who provisions it on this side of the world reads +08. `known` stays
     * false, so a screen that shows the hour is not claiming a fix. */
    *minutes = 480;
    return false;
}

int knot_local_offset(void)
{
    int minutes;

    zone_minutes(&minutes);
    return minutes;
}

bool knot_local_offset_known(void)
{
    int minutes;

    return zone_minutes(&minutes);
}
