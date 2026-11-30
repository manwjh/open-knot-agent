/* L0: a schedule entry's due point, decided at an instant the test chooses.
 *
 * The heartbeat's arithmetic is where a schedule goes wrong quietly: a board
 * that was off for three hours, a clock a time server stepped back, a Monday the
 * board spent switched off. Every case below is one of those, and none of them
 * needs a clock - `knot_beat_check` takes the instant as a parameter. */

#include "knot/beat.h"
#include "beat/beat_math.h"
#include "beat/beat_parse.h"

#include "host.h"
#include "knot/store.h"
#include "knot/settings.h"
#include "knot/tool.h"
#include "knot_internal.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static unsigned g_checks;
static unsigned g_failures;

static void probe(const char *name, bool ok)
{
    g_checks++;

    if (ok)
        return;

    g_failures++;
    fprintf(stderr, "  %s\n", name);
}

/* 2026-11-05T01:00:00Z, which is 09:00 at +08:00, on a Thursday. Every date
 * below is counted from this one, so the weekday and the hour stay visible in
 * the code instead of hiding in a literal. */
#define NOW      1793840400
#define MINUTE   60
#define HOUR     3600
#define DAY      86400
#define EAST8    (8 * HOUR)
#define TOLERANT 600 /* ten minutes */

static void once_fires_at_its_point(void)
{
    knot_beat_entry_t e = { .kind = KNOT_BEAT_ONCE, .at = NOW - MINUTE };
    int64_t due = -1;

    probe("once: a point that has passed fires",
          knot_beat_check(&e, NOW, 0, 0, MINUTE, &due) == KNOT_BEAT_FIRE &&
          due == NOW - MINUTE);

    int64_t last = due;

    probe("once: a fired point is not due again",
          knot_beat_check(&e, NOW, 0, last, MINUTE, &due) == KNOT_BEAT_NOTHING);

    e.at = NOW + MINUTE;
    due = -1;
    probe("once: a point still ahead is not due",
          knot_beat_check(&e, NOW, 0, 0, MINUTE, &due) == KNOT_BEAT_NOTHING &&
          due == 0);

    /* Five minutes late against a one-minute tolerance: the point is reported
     * so the caller can record it, and the verdict is that it was missed. */
    e.at = NOW - 5 * MINUTE;
    due = -1;
    probe("once: a point past its tolerance is missed",
          knot_beat_check(&e, NOW, 0, 0, MINUTE, &due) == KNOT_BEAT_MISSED &&
          due == e.at);

    last = due;
    probe("once: a missed point is not retried",
          knot_beat_check(&e, NOW, 0, last, MINUTE, &due) == KNOT_BEAT_NOTHING);

    probe("once: zero tolerance means no ceiling",
          knot_beat_check(&e, NOW, 0, 0, 0, &due) == KNOT_BEAT_FIRE &&
          due == e.at);
}

static void every_measures_from_the_last_firing(void)
{
    knot_beat_entry_t e = { .kind = KNOT_BEAT_EVERY, .every_minutes = 30 };
    int64_t due = 0;

    probe("every: a row never fired is due at first sighting",
          knot_beat_check(&e, NOW, 0, 0, TOLERANT, &due) == KNOT_BEAT_FIRE &&
          due == NOW);

    int64_t last = due;

    probe("every: the firing is the new anchor",
          knot_beat_check(&e, NOW, 0, last, TOLERANT, &due) == KNOT_BEAT_NOTHING);
    probe("every: a minute before the period ends is early",
          knot_beat_check(&e, NOW, 0, NOW - 29 * MINUTE, TOLERANT, &due) ==
          KNOT_BEAT_NOTHING);

    due = 0;
    probe("every: the period's end is due",
          knot_beat_check(&e, NOW, 0, NOW - 30 * MINUTE, TOLERANT, &due) ==
          KNOT_BEAT_FIRE && due == NOW);

    /* Three hours and five minutes of backlog is six whole periods. The answer
     * is the newest of them, so the board fires once five minutes late instead
     * of six times without a pause. */
    int64_t late = NOW - 3 * HOUR - 5 * MINUTE;

    due = 0;
    probe("every: a backlog collapses to its newest point",
          knot_beat_check(&e, NOW, 0, late, TOLERANT, &due) == KNOT_BEAT_FIRE &&
          due == NOW - 5 * MINUTE);
    probe("every: the same backlog past its tolerance is one miss",
          knot_beat_check(&e, NOW, 0, late, MINUTE, &due) == KNOT_BEAT_MISSED &&
          due == NOW - 5 * MINUTE);

    e.every_minutes = 0;
    probe("every: a zero period is not a schedule",
          knot_beat_check(&e, NOW, 0, 0, TOLERANT, &due) == KNOT_BEAT_NOTHING);
}

static void daily_uses_the_local_hour(void)
{
    knot_beat_entry_t e = { .kind = KNOT_BEAT_DAILY, .minute_of_day = 9 * 60 };
    int64_t due = 0;

    probe("daily: the hour the clock shows is the hour that fires",
          knot_beat_check(&e, NOW, EAST8, 0, TOLERANT, &due) == KNOT_BEAT_FIRE &&
          due == NOW);

    due = 0;
    probe("daily: a minute early finds yesterday",
          knot_beat_check(&e, NOW - MINUTE, EAST8, 0, TOLERANT, &due) ==
          KNOT_BEAT_MISSED && due == NOW - DAY);

    due = 0;
    probe("daily: a minute late still fires inside the tolerance",
          knot_beat_check(&e, NOW + MINUTE, EAST8, 0, TOLERANT, &due) ==
          KNOT_BEAT_FIRE && due == NOW);

    /* The same instant with no offset: the board's local nine o'clock was eight
     * hours ago, so that is the point it should name. */
    due = 0;
    probe("daily: the offset moves the point, not just the label",
          knot_beat_check(&e, NOW, 0, 0, 0, &due) == KNOT_BEAT_FIRE &&
          due == NOW - DAY + 8 * HOUR);

    e.minute_of_day = 24 * 60;
    probe("daily: an hour that does not exist is not a schedule",
          knot_beat_check(&e, NOW, EAST8, 0, TOLERANT, &due) ==
          KNOT_BEAT_NOTHING);
}

static void daily_honours_the_weekday_mask(void)
{
    /* Monday only, and the board is asked on a Thursday morning. */
    knot_beat_entry_t e = {
        .kind = KNOT_BEAT_DAILY,
        .weekdays = 0x01,
        .minute_of_day = 9 * 60,
    };
    int64_t due = 0;

    probe("weekday: the last Monday is where a Thursday points",
          knot_beat_check(&e, NOW, EAST8, 0, TOLERANT, &due) ==
          KNOT_BEAT_MISSED && due == NOW - 3 * DAY);

    int64_t last = due;

    probe("weekday: that Monday is not offered again",
          knot_beat_check(&e, NOW, EAST8, last, TOLERANT, &due) ==
          KNOT_BEAT_NOTHING);

    due = 0;
    probe("weekday: the next Monday fires",
          knot_beat_check(&e, NOW + 4 * DAY, EAST8, last, TOLERANT, &due) ==
          KNOT_BEAT_FIRE && due == NOW + 4 * DAY);

    /* Zero and all seven bits are the same promise, and a row may spell it
     * either way. */
    e.weekdays = 0x7f;
    due = 0;
    probe("weekday: all seven named is every day",
          knot_beat_check(&e, NOW, EAST8, 0, TOLERANT, &due) == KNOT_BEAT_FIRE &&
          due == NOW);
}

static void a_clock_that_went_back_is_named(void)
{
    knot_beat_entry_t e = { .kind = KNOT_BEAT_DAILY, .minute_of_day = 9 * 60 };
    int64_t due = -1;

    probe("rewound: a firing ahead of now is not trusted",
          knot_beat_check(&e, NOW, EAST8, NOW + HOUR, TOLERANT, &due) ==
          KNOT_BEAT_REWOUND && due == 0);

    /* What the caller does about it: clear the anchor, and the next check names
     * a point it can act on instead of waiting for real time to catch up. */
    due = 0;
    probe("rewound: clearing the anchor is the repair",
          knot_beat_check(&e, NOW, EAST8, 0, TOLERANT, &due) == KNOT_BEAT_FIRE &&
          due == NOW);
}

static void rows_that_cannot_run_are_silent(void)
{
    knot_beat_entry_t e = { .kind = KNOT_BEAT_ONCE, .at = NOW - MINUTE };
    int64_t due = 0;

    probe("guard: no entry is no verdict",
          knot_beat_check(NULL, NOW, 0, 0, 0, &due) == KNOT_BEAT_NOTHING);
    probe("guard: no clock runs nothing",
          knot_beat_check(&e, 0, 0, 0, 0, &due) == KNOT_BEAT_NOTHING);

    e.kind = 99;
    probe("guard: an unknown kind is not a schedule",
          knot_beat_check(&e, NOW, 0, 0, 0, &due) == KNOT_BEAT_NOTHING);

    e.kind = KNOT_BEAT_ONCE;
    probe("guard: the due pointer may be absent",
          knot_beat_check(&e, NOW, 0, 0, TOLERANT, NULL) == KNOT_BEAT_FIRE);
}

/* ---- the forward query a surface asks ---- */

/* `knot_beat_next` is the look-ahead twin of `knot_beat_check`: the same entry,
 * projected forward so a display can name the next firing without running the
 * beat or spending a row. */
static void the_forward_queries_name_what_comes_next(void)
{
    knot_beat_entry_t e = { .kind = KNOT_BEAT_ONCE, .at = NOW + MINUTE };
    int64_t due = -1;

    probe("next once: a point still ahead is the next",
          knot_beat_next(&e, NOW, 0, 0, &due) && due == NOW + MINUTE);

    due = -1;
    probe("next once: a point already fired has no next",
          !knot_beat_next(&e, NOW, 0, NOW + MINUTE, &due) && due == 0);

    e.kind = KNOT_BEAT_EVERY;
    e.every_minutes = 30;
    due = -1;
    probe("next every: a row never fired is due now",
          knot_beat_next(&e, NOW, 0, 0, &due) && due == NOW);

    due = -1;
    probe("next every: a fired row names the next period",
          knot_beat_next(&e, NOW, 0, NOW, &due) && due == NOW + 30 * MINUTE);

    due = -1;
    probe("next every: a backlog names the newest due point, not the oldest",
          knot_beat_next(&e, NOW + 65 * MINUTE, 0, NOW, &due) &&
          due == NOW + 60 * MINUTE);

    e.every_minutes = 0;
    due = -1;
    probe("next every: a zero period has no next",
          !knot_beat_next(&e, NOW, 0, 0, &due));

    e.kind = KNOT_BEAT_DAILY;
    e.minute_of_day = 9 * 60;
    e.weekdays = 0;
    due = -1;
    probe("next daily: the hour itself is the next",
          knot_beat_next(&e, NOW, EAST8, 0, &due) && due == NOW);

    due = -1;
    probe("next daily: a minute past it points to tomorrow",
          knot_beat_next(&e, NOW + MINUTE, EAST8, 0, &due) && due == NOW + DAY);

    due = -1;
    probe("next daily: today's firing is not offered again",
          knot_beat_next(&e, NOW, EAST8, NOW, &due) && due == NOW + DAY);

    e.weekdays = 0x01; /* Monday only, and NOW is a Thursday */
    due = -1;
    probe("next daily: the mask skips to the next named day",
          knot_beat_next(&e, NOW, EAST8, 0, &due) && due == NOW + 4 * DAY);

    due = -1;
    probe("next daily: a fired weekday advances to the following week",
          knot_beat_next(&e, NOW + 4 * DAY, EAST8, NOW + 4 * DAY, &due) &&
          due == NOW + 11 * DAY);

    e.minute_of_day = 24 * 60;
    due = -1;
    probe("next daily: an hour that does not exist has no next",
          !knot_beat_next(&e, NOW, EAST8, 0, &due));

    probe("next guard: no entry and no clock answer no next",
          !knot_beat_next(NULL, NOW, 0, 0, &due) &&
          !knot_beat_next(&e, 0, 0, 0, &due));
}

/* ---- the format a person types ---- */

static knot_beat_line_t parse(const char *text, knot_beat_row_t *row)
{
    const char *why = NULL;

    return knot_beat_parse(text, strlen(text), row, &why);
}

static bool refused(const char *text)
{
    knot_beat_row_t row;

    return parse(text, &row) == KNOT_BEAT_LINE_BAD;
}

static void a_row_reads_as_a_person_writes_it(void)
{
    knot_beat_row_t row;

    probe("parse: a comment is not a row",
          parse("# every 5m board", &row) == KNOT_BEAT_LINE_BLANK);
    probe("parse: nor is an empty line", parse("", &row) == KNOT_BEAT_LINE_BLANK);

    probe("parse: every takes its period in minutes",
          parse("every 30m board", &row) == KNOT_BEAT_LINE_OK &&
          row.entry.kind == KNOT_BEAT_EVERY && row.entry.every_minutes == 30 &&
          strcmp(row.tool, "board") == 0);
    probe("parse: a row with no arguments is the empty object",
          row.args_len == 2 && strcmp(row.args, "{}") == 0);
    probe("parse: arguments are kept verbatim",
          parse("every 30m board {\"op\":\"state\"}", &row) == KNOT_BEAT_LINE_OK &&
          strcmp(row.args, "{\"op\":\"state\"}") == 0 &&
          row.args_len == 14);

    probe("parse: a daily row names a local hour",
          parse("daily 09:00 brief", &row) == KNOT_BEAT_LINE_OK &&
          row.entry.kind == KNOT_BEAT_DAILY &&
          row.entry.minute_of_day == 9 * 60 && row.entry.weekdays == 0 &&
          strcmp(row.tool, "brief") == 0);
    probe("parse: the last minute of the day is a time",
          parse("daily 23:59 brief", &row) == KNOT_BEAT_LINE_OK &&
          row.entry.minute_of_day == 1439);

    probe("parse: a weekday range is five days",
          parse("daily 08:00 mon-fri brief", &row) == KNOT_BEAT_LINE_OK &&
          row.entry.weekdays == 0x1f && strcmp(row.tool, "brief") == 0);
    probe("parse: a list is the days it names",
          parse("daily 08:00 sat,sun brief", &row) == KNOT_BEAT_LINE_OK &&
          row.entry.weekdays == (0x40 | 0x20));
    probe("parse: a range may wrap around the week",
          parse("daily 08:00 fri-mon brief", &row) == KNOT_BEAT_LINE_OK &&
          row.entry.weekdays == (0x10 | 0x20 | 0x40 | 0x01));
    probe("parse: `*` is every day, the same as no day named",
          parse("daily 08:00 * brief", &row) == KNOT_BEAT_LINE_OK &&
          row.entry.weekdays == 0);

    probe("parse: once takes an epoch second",
          parse("once 1793840400 board", &row) == KNOT_BEAT_LINE_OK &&
          row.entry.kind == KNOT_BEAT_ONCE && row.entry.at == 1793840400);

    /* Ten digits can name more than a uint32 holds, and a wrap is silent: the
     * row is accepted for a moment in 2014 instead of being refused as a typo.
     * The last representable second is a row; one past it is an error. */
    probe("parse: the last epoch a word can hold is a row",
          parse("once 4294967295 board", &row) == KNOT_BEAT_LINE_OK &&
          row.entry.at == 4294967295ll);
    probe("parse: an epoch past it is refused, not wrapped",
          refused("once 4294967296 board") && refused("once 9999999999 board"));

    /* The day set is only taken when the whole word reads as one, so a tool
     * that is named after a weekday has to be written after one that is not. */
    probe("parse: a lone weekday is a day set, not a tool",
          refused("daily 08:00 mon"));
}

static void a_row_that_cannot_run_is_refused(void)
{
    probe("parse: no period unit", refused("every 30 board"));
    probe("parse: a zero period would never end", refused("every 0m board"));
    probe("parse: a period past a day is refused", refused("every 1441m board"));
    probe("parse: an hour the clock does not show", refused("daily 24:00 brief"));
    probe("parse: a minute the clock does not show", refused("daily 09:60 brief"));
    probe("parse: a time that is not HH:MM", refused("daily 9:00 brief"));
    probe("parse: a day that is not a day", refused("daily 08:00 funday brief"));
    probe("parse: a numeric range is not a day range",
          refused("daily 08:00 1-5 brief"));
    probe("parse: a kind the board does not have", refused("hourly 5 board"));
    probe("parse: a row with no tool", refused("every 5m"));
    probe("parse: arguments that are not an object", refused("every 5m board state"));
    probe("parse: arguments longer than a row may carry",
          refused("every 5m board {\"op\":\"0123456789012345678901234567890123456789"
                  "012345678901234567890123456789012345678901234567890123456789"
                  "012345678901234567890123456789\"}"));
}

/* ---- the loop around it ---- */

static unsigned g_runs;
static unsigned g_polls;

static knot_tool_rc_t count_start(const knot_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    g_runs++;
    return KNOT_TOOL_DONE;
}

/* A tool that needs two polls. The beat has to hold the core for both of them,
 * because a tool in flight is state nobody else can take over. */
static knot_tool_rc_t slow_start(const knot_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    g_runs++;
    g_polls = 0;
    return KNOT_TOOL_RUNNING;
}

static knot_tool_rc_t slow_poll(void *ctx)
{
    (void)ctx;
    g_polls++;
    return g_polls >= 2 ? KNOT_TOOL_DONE : KNOT_TOOL_RUNNING;
}

static const knot_tool_t g_tools[] = {
    { "count", "counts its calls", "{}", 0, count_start, NULL },
    { "slow", "finishes on its second poll", "{}", 0, slow_start, slow_poll },
};

/* A board with a schedule file and one tool that counts. The files are wiped
 * first: a state file left by the case above would hide the firing below. */
static bool beat_boot(const char *schedule)
{
    knot_host_files_erase();
    g_runs = 0;

    if (!knot_store_open() || knot_settings_open(knot_host_kv()) != 0)
        return false;

    knot_tools_register(g_tools, sizeof g_tools / sizeof g_tools[0]);
    knot_wire_init();

    return knot_file_write(KNOT_BEAT_FILE, schedule, strlen(schedule)) ==
           (long)strlen(schedule);
}

/* The whole of a small file, or -1 when it is not there. The tests read the
 * schedule and the history back to prove the beat wrote what a person would see. */
static long read_file(const char *path, char *out, size_t cap)
{
    knot_file_t *f = knot_file_open(path);

    if (!f)
        return -1;

    long size = knot_file_size(f);
    long got = size < 0 || (size_t)size >= cap
                   ? -1
                   : knot_file_read(f, 0, out, (size_t)size);

    knot_file_close(f);

    if (got >= 0)
        out[got] = '\0';
    return got;
}

static void a_row_runs_once_a_period(void)
{
    bool ok = beat_boot("every 1m count\n");

    knot_host_clock_set(NOW);
    knot_beat_start();
    knot_beat_poll();

    probe("beat: a row never fired runs at the first look", ok && g_runs == 1);

    knot_beat_poll();
    probe("beat: the same minute does not run it twice", g_runs == 1);

    knot_host_clock_set(NOW + 60);
    knot_beat_poll();
    probe("beat: the next minute runs it", g_runs == 2);

    /* Three hours of the board being off is one firing, not one per period. */
    knot_host_clock_set(NOW + 3 * HOUR);
    knot_beat_poll();
    probe("beat: a backlog is one firing", g_runs == 3);

    knot_beat_poll();
    probe("beat: and the backlog is spent", g_runs == 3);
}

static void a_firing_survives_a_restart(void)
{
    bool ok = beat_boot("every 1m count\n");

    knot_host_clock_set(NOW);
    knot_beat_start();
    knot_beat_poll();

    /* The board restarts inside the same minute. The anchor is read back, so the
     * row does not run again for a firing that has already happened. */
    knot_beat_start();
    knot_beat_poll();

    probe("beat: a restart inside the minute does not run the row again",
          ok && g_runs == 1);

    knot_host_clock_set(NOW + 60);
    knot_beat_poll();
    probe("beat: and the next minute still runs it", g_runs == 2);
}

/* A tool that spans steps owns the core until it answers, and a question
 * arriving in the middle waits rather than racing it for the sink. */
static void a_tool_in_flight_holds_the_core(void)
{
    bool ok = beat_boot("every 1m slow\n");

    knot_host_clock_set(NOW);
    knot_beat_start();

    bool started = knot_beat_poll();
    bool waited = knot_beat_poll();
    bool done = knot_beat_poll();

    probe("beat: a row that starts across steps holds the core",
          ok && started && waited && g_runs == 1);
    probe("beat: and gives it back when the tool answers", !done);

    /* A question already in hand is a person waiting, so the row waits: a
     * schedule that took the core from an ask would be a board that ignores the
     * hand in front of it. */
    ok = beat_boot("every 1m count\n");
    knot_beat_start();
    knot_core.has_question = true;
    knot_beat_poll();

    probe("beat: a held question keeps the schedule out",
          ok && g_runs == 0);

    knot_core.has_question = false;
    knot_host_clock_set(NOW + 60);
    knot_beat_poll();

    probe("beat: and the row runs once the question has gone", g_runs == 1);

    /* The cable's own `call` claims the same core. The row keeps its firing -
     * nothing is recorded while it waits - and runs at its next look. */
    ok = beat_boot("every 1m count\n");
    knot_host_clock_set(NOW);
    knot_beat_start();
    bool claimed = knot_tools_claim();

    knot_beat_poll();
    bool held_back = g_runs == 0;

    knot_tools_release();
    knot_host_clock_set(NOW + 60);
    knot_beat_poll();

    probe("beat: a claim from the cable delays the row and does not lose it",
          ok && claimed && held_back && g_runs == 1);
}

/* A restart in the middle of a run must not repeat it. The firing is written
 * before the tool starts, so the row that was in flight is spent - a run done
 * twice is a side effect only the person could notice, and they are not there. */static void a_restart_mid_run_does_not_repeat_it(void)
{
    bool ok = beat_boot("every 1m slow\n");

    knot_host_clock_set(NOW);
    knot_beat_start();
    knot_beat_poll();

    bool started = g_runs == 1;

    /* The power goes here: the tool was midway through its second poll. */
    knot_beat_start();
    knot_beat_poll();

    probe("beat: a run cut by a restart is not run again",
          ok && started && g_runs == 1);
}

/* The wiring, not the policy: a step of the loop reaches the beat through `idle`
 * and nowhere else, which is what makes "between turns" true of the shipped
 * binary rather than of this file's own calls. */
static void a_loop_step_reaches_the_beat(void)
{
    bool ok = beat_boot("every 1m count\n");

    knot_host_clock_set(NOW);
    knot_beat_start();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;

    knot_loop_advance();

    probe("beat: one loop step at idle runs the row", ok && g_runs == 1);

    knot_loop_advance();
    probe("beat: and the next step in the same minute does not",
          g_runs == 1);
}

static void nothing_runs_without_a_schedule_or_an_hour(void)
{
    bool ok = beat_boot("");

    knot_host_clock_set(NOW);
    knot_beat_start();

    probe("beat: no schedule is no beat", ok && !knot_beat_poll() && g_runs == 0);

    /* One bad line costs that line and not the schedule: a person editing this
     * by hand has to be able to see which line was refused and still run the
     * rest. */
    ok = beat_boot("hourly 5 count\nevery 1m count\n");
    knot_beat_start();
    knot_beat_poll();

    probe("beat: a refused line leaves the others running", ok && g_runs == 1);

    /* A row naming a tool this build does not offer is a build difference, not a
     * crash - and it must not hold the core while it fails. */
    ok = beat_boot("every 1m missing\n");
    knot_beat_start();
    knot_beat_poll();

    probe("beat: a row naming no offered tool runs nothing", ok && g_runs == 0);

    ok = beat_boot("every 1m count\n");
    knot_host_clock_none(true);
    knot_beat_start();
    knot_beat_poll();

    probe("beat: no clock, no firing", ok && g_runs == 0);

    knot_host_clock_none(false);
}

/* A schedule written after the boot is read again on demand. Without this the
 * file was read once, so a row added by the cable or by the model sat there while
 * the caller believed it had taken, and the only sign otherwise was a reset the
 * caller never asked for. */
static void a_reload_reads_the_schedule_again(void)
{
    bool ok = beat_boot("every 1m count\n");

    knot_host_clock_set(NOW);
    knot_beat_start();

    probe("beat: a reload answers the rows it read", ok && knot_beat_reload() == 1);
    probe("beat: and refuses nothing it could read",
          knot_beat_refused()[0] == '\0');

    knot_beat_poll();
    probe("beat: the row that was reloaded runs", g_runs == 1);

    /* An emptied file means the board stops doing the work, not that it keeps the
     * row it happened to read at boot. */
    ok = knot_file_write(KNOT_BEAT_FILE, "", 0) == 0;
    probe("beat: an emptied schedule reloads to no rows", ok && knot_beat_reload() == 0);

    knot_host_clock_set(NOW + 60);
    knot_beat_poll();
    probe("beat: and nothing runs from it", g_runs == 1);

    /* And a row put back starts without a reset. */
    ok = knot_file_write(KNOT_BEAT_FILE, "every 1m count\n", 15) == 15;
    probe("beat: a row written back reloads", ok && knot_beat_reload() == 1);

    knot_host_clock_set(NOW + 120);
    knot_beat_poll();
    probe("beat: and runs at the next minute", g_runs == 2);

    /* The count is not the whole answer: a line the read refused has to come back
     * with its number and reason, or the caller is told "nothing is scheduled"
     * about a file it just wrote. */
    ok = knot_file_write(KNOT_BEAT_FILE, "every 1m count nothing\n", 24) == 24;
    knot_beat_reload();
    probe("beat: a row that would not read is named",
          ok && strstr(knot_beat_refused(), "line 1") != NULL);
}

/* ---- the once row's own lifetime ---- */

/* A once row is spent the moment it fires: the next look removes it from the
 * schedule file, and the history file holds what it did. The comment beside it
 * survives, because the file is written back from the bytes that were read. */
static void a_once_row_leaves_and_is_recorded(void)
{
    bool ok = beat_boot("# a one-shot\nonce 1793840400 count\n");

    knot_host_clock_set(NOW);
    knot_beat_start();
    knot_beat_poll();

    probe("once: it fires", ok && g_runs == 1);

    char hist[256];
    long hlen = read_file(KNOT_BEAT_HISTORY, hist, sizeof hist);

    probe("once: the history records the run and the ok",
          hlen > 0 && strstr(hist, "run count") != NULL &&
          strstr(hist, "ok count") != NULL);

    /* The next look, one minute on, reaps the spent row. */
    knot_host_clock_set(NOW + 60);
    knot_beat_poll();

    char text[128];
    long got = read_file(KNOT_BEAT_FILE, text, sizeof text);

    probe("once: the spent row leaves the schedule",
          got > 0 && strstr(text, "once") == NULL);
    probe("once: the comment beside it survives",
          got > 0 && strstr(text, "# a one-shot") != NULL);
}

/* A point past the tolerance is missed, not run - and the miss is recorded in
 * the history and the row leaves the schedule the same as a firing would. */
static void a_missed_once_row_is_recorded_and_leaves(void)
{
    bool ok = beat_boot("once 1793839800 count\n");

    knot_host_clock_set(NOW);
    knot_beat_start();
    knot_beat_poll();

    probe("miss: the row does not run", ok && g_runs == 0);

    char hist[256];
    long hlen = read_file(KNOT_BEAT_HISTORY, hist, sizeof hist);

    probe("miss: the history records the miss",
          hlen > 0 && strstr(hist, "miss count") != NULL);

    knot_host_clock_set(NOW + 60);
    knot_beat_poll();

    char text[128];
    long got = read_file(KNOT_BEAT_FILE, text, sizeof text);

    probe("miss: the spent row leaves the schedule",
          got >= 0 && strstr(text, "once") == NULL);
}

/* A repeating row is not a once row: it stays after it fires, for the next
 * period to reach. */
static void a_repeating_row_is_not_reaped(void)
{
    bool ok = beat_boot("every 1m count\n");

    knot_host_clock_set(NOW);
    knot_beat_start();
    knot_beat_poll();

    knot_host_clock_set(NOW + 60);
    knot_beat_poll();

    probe("every: the row fires at both minutes", ok && g_runs == 2);

    char text[128];
    long got = read_file(KNOT_BEAT_FILE, text, sizeof text);

    probe("every: the row is still in the schedule",
          got > 0 && strstr(text, "every 1m count") != NULL);
}

/* The read-back plane the agenda face draws from: rows, their next due points
 * and the firing account, all answered in memory without running the beat. */
static void the_schedule_reads_back_for_a_surface(void)
{
    bool ok = beat_boot("daily 09:00 count\nevery 30m count\n");

    knot_host_clock_set(NOW);
    knot_beat_start();
    (void)knot_settings_set("time.utc_offset", "+08:00");

    probe("surface: the row count is what was read",
          ok && knot_beat_count() == 2);
    probe("surface: a row's tool is read back by index",
          strcmp(knot_beat_row_tool(0), "count") == 0 &&
          strcmp(knot_beat_row_tool(1), "count") == 0);
    probe("surface: a row's arguments are read back verbatim",
          strcmp(knot_beat_row_text(0), "{}") == 0 &&
          strcmp(knot_beat_row_text(1), "{}") == 0);
    probe("surface: an index past the rows reads empty",
          knot_beat_row_tool(2)[0] == '\0' &&
          knot_beat_row_tool(-1)[0] == '\0');

    probe("surface: a daily row names its hour as the next due",
          knot_beat_next_due(0) == NOW);
    probe("surface: a never-fired every row is due now",
          knot_beat_next_due(1) == NOW);
    probe("surface: an index past the rows has no due",
          knot_beat_next_due(2) == 0 && knot_beat_next_due(-1) == 0);

    char hist[128];
    int before = knot_beat_history(hist, sizeof hist);

    probe("surface: a schedule that never ran has no history", before == 0);

    knot_beat_poll();
    knot_host_clock_set(NOW + 60);
    knot_beat_poll();

    int after = knot_beat_history(hist, sizeof hist);

    probe("surface: a firing writes its account to the history",
          after > 0 && strstr(hist, "run count") != NULL);
}

int main(void)
{
    once_fires_at_its_point();
    every_measures_from_the_last_firing();
    daily_uses_the_local_hour();
    daily_honours_the_weekday_mask();
    a_clock_that_went_back_is_named();
    rows_that_cannot_run_are_silent();
    the_forward_queries_name_what_comes_next();

    a_row_reads_as_a_person_writes_it();
    a_row_that_cannot_run_is_refused();

    a_row_runs_once_a_period();
    a_firing_survives_a_restart();
    a_tool_in_flight_holds_the_core();
    a_restart_mid_run_does_not_repeat_it();
    a_loop_step_reaches_the_beat();
    nothing_runs_without_a_schedule_or_an_hour();
    a_reload_reads_the_schedule_again();

    a_once_row_leaves_and_is_recorded();
    a_missed_once_row_is_recorded_and_leaves();
    a_repeating_row_is_not_reaped();
    the_schedule_reads_back_for_a_surface();

    if (g_failures) {
        fprintf(stderr, "beat: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("beat: %u checks passed\n", g_checks);
    return 0;
}
