#ifndef KNOT_REMINDTOOL_H
#define KNOT_REMINDTOOL_H

#include "knot/op.h"
#include "knot/tool.h"

#include <stddef.h>

/* Reminders as one tool, and one subject: a thing the board says at an hour.
 *
 * A reminder is a row of the beat's schedule in the shape a person thinks in.
 * The tool does the arithmetic the beat deliberately does not - a local hour
 * turned into an epoch second, an offset turned into a difference - so a model
 * that says "in ten minutes" or "at 2026-11-24 09:00" never has to write the
 * schedule file by hand and never has to decide which hour the board counts in.
 *
 * Three verbs, one domain:
 *
 *   add     when  (+10m, +90s, +2h, +1d, or seconds) - one point, now plus a gap
 *           at    (YYYY-MM-DD HH:MM, the board's local hour) - one point
 *           daily (HH:MM, local, with an optional day mask) - every day
 *           ring  (alarm, remind, notify, warn or call) - the tune at the hour
 *   list    the reminders now scheduled, newest first, by id
 *   cancel  drop one reminder by its id
 *
 * The id is the tool's own (`r<epoch>`), written into the voice call the row
 * makes, so a reminder can be found and dropped later without touching the
 * schedule's own row-number identity. The row a reminder becomes is
 * `voice {"op":"ring","name":"...","text":"...","id":"..."}`: the beat fires
 * it at the hour, the board sounds the tune out of its own sine table, and the
 * words, when there are any, follow it. */

#define KNOT_REMIND_TOOL_NAME "remind"
#define KNOT_REMIND_TOOL_SUMMARY \
    "Reminders on the board's clock: add sets a one-off or a daily one, list " \
    "reads them back, cancel drops one by id."

#define KNOT_REMIND_TOOL_SCHEMA \
    "{\"type\":\"object\",\"properties\":{" \
    "\"op\":{\"type\":\"string\"," \
    "\"enum\":[\"add\",\"list\",\"cancel\"]}," \
    "\"when\":{\"type\":\"string\",\"description\":\"add: how far off - +10m, " \
    "+90s, +2h, +1d, or bare seconds\"}," \
    "\"at\":{\"type\":\"string\",\"description\":\"add: one local hour, " \
    "YYYY-MM-DD HH:MM\"}," \
    "\"daily\":{\"type\":\"string\",\"description\":\"add: an hour every day, " \
    "local HH:MM\"}," \
    "\"days\":{\"type\":\"string\",\"description\":\"add daily: the days, " \
    "mon-fri, sat,sun or *\"}," \
    "\"text\":{\"type\":\"string\",\"description\":\"add: the words said after " \
    "the tune; none is the tune alone\"}," \
    "\"ring\":{\"type\":\"string\",\"description\":\"add: the ringtone - " \
    "alarm, remind, notify, warn or call (default remind)\"}," \
    "\"id\":{\"type\":\"string\",\"description\":\"cancel: the reminder to " \
    "drop\"}}," \
    "\"required\":[\"op\"]}"

/* Room for one answer, terminator included. */
#define KNOT_REMIND_TEXT_MAX 512u

/* Answer one request into `out`. Split from the entry point so a suite can read
 * the answer without a cable to read it from. */
knot_tool_rc_t knot_remind_run(const char *args, size_t len, char *out,
                               size_t cap, size_t *used);

knot_tool_rc_t knot_remind_start(const knot_args_t *args, void *ctx);

/* The verbs this tool answers, for `op_test`: every row marked `model` has to
 * be in the schema's enum, and every name in the enum has to be a row. */
const knot_op_t *knot_remind_ops(size_t *count);

#endif
