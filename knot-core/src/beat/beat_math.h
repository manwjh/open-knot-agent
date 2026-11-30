#ifndef KNOT_BEAT_MATH_H
#define KNOT_BEAT_MATH_H

#include <stdbool.h>
#include <stdint.h>

/* When a schedule entry is due, decided without a clock, a volume or a tool.
 *
 * The whole policy is one call, so a suite can reach any instant - a backlog of
 * three hours, a clock a time server stepped back, a Monday the board spent
 * switched off - without waiting one of them out. `beat.c` owns the running and
 * the writing; nothing here reads a clock or a setting.
 *
 * A board with no time fix runs nothing: `now` is epoch seconds, and zero or
 * less is the absent clock. Interval entries are measured on the same clock as
 * calendar entries, which keeps "the board did not know the hour" one answer
 * instead of one rule per kind. */

typedef enum {
    KNOT_BEAT_ONCE,   /* `at`: one epoch second */
    KNOT_BEAT_EVERY,  /* `every_minutes` after the last firing */
    KNOT_BEAT_DAILY   /* `minute_of_day` local, on the days `weekdays` names */
} knot_beat_kind_t;

/* One row of the schedule file. */
typedef struct {
    uint8_t kind;
    /* Monday is bit 0 and Sunday bit 6. Zero means every day, because "no day
     * named" and "all seven named" are the same promise, and a row that means
     * "every day" should not have to spell out seven bits to say it. */
    uint8_t weekdays;
    uint16_t minute_of_day;  /* local minutes since midnight, 0..1439 */
    uint16_t every_minutes;  /* period, 1..1440 */
    int64_t at;              /* epoch seconds */
} knot_beat_entry_t;

typedef enum {
    KNOT_BEAT_NOTHING = 0,  /* not due */
    KNOT_BEAT_FIRE,         /* due, inside `grace_s` */
    KNOT_BEAT_MISSED,       /* due, but older than `grace_s` */
    KNOT_BEAT_REWOUND       /* `last_fired` is ahead of `now`: the clock went back */
} knot_beat_verdict_t;

/* The verdict for one entry, with *due set to the point it decided on.
 *
 * *due is the newest possible point at or before `now`, never the oldest missed
 * one: a board that was off for three hours fires once, not six times. A caller
 * that receives FIRE or MISSED writes `last_fired = *due`, which is also what
 * stops a missed point from being retried for ever.
 *
 * `grace_s` is the tolerated lateness. Zero means no ceiling, because a schedule
 * that never skips is a choice and zero is the only spelling it has; any other
 * value is a ceiling in seconds.
 *
 * `offset_s` is the local offset in seconds east of UTC, used by DAILY alone.
 */
knot_beat_verdict_t knot_beat_check(const knot_beat_entry_t *entry, int64_t now,
                                    int32_t offset_s, int64_t last_fired,
                                    uint32_t grace_s, int64_t *due);

/* The next point at or after `now` a row will fire, for a surface that reads the
 * schedule rather than runs it: the agenda's "in 34 minutes" is this, not the
 * past-due point a firing wants. False when the row has no next point - a spent
 * `once` - or the clock is absent. A row that never fired fires at once, so the
 * answer is `now` rather than "one period from whenever the power came back". */
bool knot_beat_next(const knot_beat_entry_t *entry, int64_t now, int32_t offset_s,
                    int64_t last_fired, int64_t *due);

#endif
