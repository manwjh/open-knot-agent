#include "beat_math.h"

#include <stdbool.h>

#define SECONDS_PER_MINUTE 60
#define SECONDS_PER_DAY    86400

/* 1970-01-01 was a Thursday, and Monday is bit 0, so Thursday is 3. */
#define EPOCH_WEEKDAY 3

static bool due_once(const knot_beat_entry_t *e, int64_t now, int64_t *due)
{
    if (e->at <= 0 || e->at > now)
        return false;

    *due = e->at;
    return true;
}

static bool due_every(const knot_beat_entry_t *e, int64_t now, int64_t last,
                      int64_t *due)
{
    if (e->every_minutes == 0)
        return false;

    /* A row that was never fired is due the first time the board looks: coming
     * up is the only moment an anchor exists, and waiting one period for it
     * would make the first run depend on when the power came back. */
    if (last <= 0) {
        *due = now;
        return true;
    }

    int64_t period = (int64_t)e->every_minutes * SECONDS_PER_MINUTE;
    int64_t steps = (now - last) / period;

    /* The newest missed point, not the oldest: one step is "not yet", and
     * anything above one collapses into a single firing. */
    if (steps == 0)
        return false;

    *due = last + steps * period;
    return true;
}

static unsigned weekday_of(int64_t day)
{
    return (unsigned)((day + EPOCH_WEEKDAY) % 7);
}

static bool due_daily(const knot_beat_entry_t *e, int64_t now, int32_t offset_s,
                      int64_t *due)
{
    if (e->minute_of_day >= 24u * 60u)
        return false;

    int64_t local = now + offset_s;

    /* A local day is only meaningful on the positive side of the epoch; a
     * negative one would index the week backwards, and no wall clock a board
     * can report lands there. */
    if (local <= 0)
        return false;

    int64_t day = local / SECONDS_PER_DAY;
    int64_t want = (int64_t)e->minute_of_day * SECONDS_PER_MINUTE;

    /* Seven days back is every day a mask can name, so the search is bounded by
     * the week rather than by how long the board was off. */
    for (unsigned back = 0; back <= 7; back++) {
        int64_t candidate = day - (int64_t)back;

        if (candidate < 0)
            return false;
        if (e->weekdays && !(e->weekdays & (1u << weekday_of(candidate))))
            continue;

        int64_t at = candidate * SECONDS_PER_DAY + want;

        /* Backing up past today's hour is what makes the answer the newest point
         * that has actually passed rather than the next one to come. */
        if (at <= local) {
            *due = at - offset_s;
            return true;
        }
    }

    return false;
}

knot_beat_verdict_t knot_beat_check(const knot_beat_entry_t *entry, int64_t now,
                                    int32_t offset_s, int64_t last_fired,
                                    uint32_t grace_s, int64_t *due)
{
    int64_t at = 0;
    bool found;

    if (due)
        *due = 0;
    if (!entry || now <= 0)
        return KNOT_BEAT_NOTHING;

    /* The clock can be stepped backwards by a time server or by a person.
     * Without this the newest firing sits in the future and the entry stays
     * silent until real time catches up with it, which can be hours. */
    if (last_fired > now)
        return KNOT_BEAT_REWOUND;

    switch (entry->kind) {
    case KNOT_BEAT_ONCE:  found = due_once(entry, now, &at); break;
    case KNOT_BEAT_EVERY: found = due_every(entry, now, last_fired, &at); break;
    case KNOT_BEAT_DAILY: found = due_daily(entry, now, offset_s, &at); break;
    default:              found = false; break;
    }

    if (!found || last_fired >= at)
        return KNOT_BEAT_NOTHING;
    if (due)
        *due = at;

    /* A point already handled is not due again, and a point older than the
     * tolerance is recorded rather than run: a morning brief that reaches the
     * board at six in the evening is noise, not a late brief. */
    if (grace_s && (uint64_t)(now - at) > grace_s)
        return KNOT_BEAT_MISSED;

    return KNOT_BEAT_FIRE;
}

/* The forward twin of `due_once`: the once point still ahead of what the board
 * has fired. A point already fired (or behind it) is spent, so there is no next. */
static bool next_once(const knot_beat_entry_t *e, int64_t last, int64_t *due)
{
    if (e->at <= 0 || last >= e->at)
        return false;

    *due = e->at;
    return true;
}

/* The forward twin of `due_every`: the period's next step. A row that never
 * fired is due the moment the board can say the hour. */
static bool next_every(const knot_beat_entry_t *e, int64_t now, int64_t last,
                       int64_t *due)
{
    if (e->every_minutes == 0)
        return false;

    if (last <= 0) {
        *due = now;
        return true;
    }

    const int64_t period = (int64_t)e->every_minutes * SECONDS_PER_MINUTE;
    const int64_t steps = (now - last) / period;

    /* Within one period the next point is ahead. After a longer sleep the
     * newest unhandled point is already due; it, not the oldest backlog point,
     * is the same one `due_every` will offer to the firing path. */
    *due = last + (steps > 0 ? steps : 1) * period;
    return true;
}

/* The forward twin of `due_daily`: the first named weekday's hour at or after
 * now, within the week the mask can name. */
static bool next_daily(const knot_beat_entry_t *e, int64_t now, int32_t offset_s,
                       int64_t last_fired, int64_t *due)
{
    if (e->minute_of_day >= 24u * 60u)
        return false;

    int64_t local = now + offset_s;

    if (local <= 0)
        return false;

    int64_t day = local / SECONDS_PER_DAY;
    int64_t want = (int64_t)e->minute_of_day * SECONDS_PER_MINUTE;

    for (unsigned fwd = 0; fwd <= 7; fwd++) {
        int64_t candidate = day + (int64_t)fwd;

        if (e->weekdays && !(e->weekdays & (1u << weekday_of(candidate))))
            continue;

        int64_t at = candidate * SECONDS_PER_DAY + want;

        if (at >= local && last_fired < at - offset_s) {
            *due = at - offset_s;
            return true;
        }
    }
    return false;
}

bool knot_beat_next(const knot_beat_entry_t *entry, int64_t now, int32_t offset_s,
                    int64_t last_fired, int64_t *due)
{
    int64_t at = 0;
    bool found;

    if (due)
        *due = 0;
    if (!entry || now <= 0)
        return false;

    /* The `next_*` twins write `*due` on their return-true path alone, so a
     * local holds the answer and `due` is read only once it is optional, the
     * same discipline `knot_beat_check` keeps: a caller that asks for no point
     * is one answer, not a crash. */
    switch (entry->kind) {
    case KNOT_BEAT_ONCE:  found = next_once(entry, last_fired, &at); break;
    case KNOT_BEAT_EVERY: found = next_every(entry, now, last_fired, &at); break;
    case KNOT_BEAT_DAILY: found = next_daily(entry, now, offset_s, last_fired, &at); break;
    default:              found = false; break;
    }

    if (found && due)
        *due = at;
    return found;
}
