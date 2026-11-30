/* L0: the remind tool, which is the beat's schedule in a shape a person thinks
 * in.
 *
 * A reminder is a row of `/beat/schedule.txt` the tool writes and reads back,
 * so the probes here hold the two contracts the tool keeps:
 *
 *   - the hour a person named is the hour the row fires at, whether they said
 *     "in ten minutes", "at a local hour", or "every day at a local hour";
 *   - the id the tool issued finds and drops exactly that one row, and the
 *     state file's anchors move with it, so a later row keeps its firing. */

#include "knot/beat.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/tool.h"
#include "knot_internal.h"
#include "tools/remindtool.h"

#include "host.h"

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

/* 2026-11-05T01:00:00Z, which is 09:00 at +08:00. */
#define NOW      1793840400
#define MINUTE   60
#define HOUR     3600

static void remind_boot(void)
{
    knot_host_files_erase();
    (void)knot_store_open();
    (void)knot_settings_open(knot_host_kv());
    knot_wire_init();
    knot_host_clock_set(NOW);
    knot_beat_start();
}

static knot_tool_rc_t call(const char *json, char *out, size_t cap)
{
    size_t used = 0;

    return knot_remind_run(json, strlen(json), out, cap, &used);
}

/* The whole of a small file, or -1 when it is not there. */
static long read_file(const char *path, char *out, size_t cap)
{
    knot_file_t *f = knot_file_open(path);

    if (!f)
        return -1;

    long size = knot_file_size(f);
    long got = size < 0 || (size_t)size >= cap ? -1 : knot_file_read(f, 0, out,
                                                                     (size_t)size);

    knot_file_close(f);

    if (got >= 0)
        out[got] = '\0';
    return got;
}

/* ---- a one-off reminder ---- */

static void a_gap_becomes_a_once_row(void)
{
    remind_boot();
    char out[512];

    knot_tool_rc_t rc = call("{\"op\":\"add\",\"when\":\"+10m\","
                             "\"text\":\"drink water\"}", out, sizeof out);

    char sched[512];
    long got = read_file(KNOT_BEAT_FILE, sched, sizeof sched);

    probe("when: a gap adds a row", rc == KNOT_TOOL_DONE && got > 0);
    probe("when: the row is once at now plus the gap",
          strstr(sched, "once 1793841000 voice") != NULL);
    probe("when: the words and the id ride in the arguments",
          strstr(sched, "\"text\":\"drink water\"") != NULL &&
          strstr(sched, "\"id\":\"r1793840400\"") != NULL);

    /* Bare seconds and an hour read the same way. */
    remind_boot();
    rc = call("{\"op\":\"add\",\"when\":\"90s\",\"text\":\"x\"}", out, sizeof out);
    got = read_file(KNOT_BEAT_FILE, sched, sizeof sched);
    probe("when: bare seconds is a gap of seconds",
          rc == KNOT_TOOL_DONE && strstr(sched, "once 1793840490") != NULL);

    remind_boot();
    rc = call("{\"op\":\"add\",\"when\":\"+2h\",\"text\":\"x\"}", out, sizeof out);
    got = read_file(KNOT_BEAT_FILE, sched, sizeof sched);
    probe("when: an hour multiplies",
          rc == KNOT_TOOL_DONE && strstr(sched, "once 1793847600") != NULL);

    remind_boot();
    rc = call("{\"op\":\"add\",\"when\":\"zero\",\"text\":\"x\"}", out, sizeof out);
    probe("when: a gap that does not read is refused",
          rc == KNOT_TOOL_FAILED && strstr(out, "when") != NULL);
}

static void a_local_hour_becomes_the_right_epoch(void)
{
    remind_boot();
    (void)knot_settings_set("time.utc_offset", "+08:00");
    char out[512];

    /* 2026-11-24 09:00 local (+08:00) is 01:00 UTC that day, which is 19 days
     * after NOW. */
    knot_tool_rc_t rc = call("{\"op\":\"add\",\"at\":\"2026-11-24 09:00\","
                             "\"text\":\"meeting\"}", out, sizeof out);

    char sched[512];
    long got = read_file(KNOT_BEAT_FILE, sched, sizeof sched);

    probe("at: a local hour is one epoch point", rc == KNOT_TOOL_DONE && got > 0);
    probe("at: the epoch is the local hour minus the offset",
          strstr(sched, "once 1795482000 voice") != NULL);

    remind_boot();
    rc = call("{\"op\":\"add\",\"at\":\"2026-11-04 09:00\",\"text\":\"x\"}",
              out, sizeof out);
    probe("at: an hour already past is refused",
          rc == KNOT_TOOL_FAILED && strstr(out, "past") != NULL);

    remind_boot();
    rc = call("{\"op\":\"add\",\"at\":\"tomorrow\",\"text\":\"x\"}", out, sizeof out);
    probe("at: a date that does not read is refused",
          rc == KNOT_TOOL_FAILED && strstr(out, "at") != NULL);
}

/* ---- a daily reminder ---- */

static void a_daily_row_is_a_local_hour(void)
{
    remind_boot();
    char out[512];

    knot_tool_rc_t rc = call("{\"op\":\"add\",\"daily\":\"09:00\","
                             "\"text\":\"stand up\"}", out, sizeof out);

    char sched[512];
    long got = read_file(KNOT_BEAT_FILE, sched, sizeof sched);

    probe("daily: an hour every day is a daily row", rc == KNOT_TOOL_DONE && got > 0);
    probe("daily: the local hour is written, never an epoch",
          strstr(sched, "daily 09:00 voice") != NULL);

    remind_boot();
    rc = call("{\"op\":\"add\",\"daily\":\"09:00\",\"days\":\"mon-fri\","
              "\"text\":\"standup\"}", out, sizeof out);
    got = read_file(KNOT_BEAT_FILE, sched, sizeof sched);
    probe("daily: a day mask rides after the hour",
          rc == KNOT_TOOL_DONE && strstr(sched, "daily 09:00 mon-fri voice") != NULL);

    remind_boot();
    rc = call("{\"op\":\"add\",\"daily\":\"9am\",\"text\":\"x\"}", out, sizeof out);
    probe("daily: an hour that does not read is refused",
          rc == KNOT_TOOL_FAILED && strstr(out, "daily") != NULL);
}

/* ---- the ring names the event ---- */

static void the_ring_names_the_event(void)
{
    remind_boot();
    char out[512];
    char sched[512];

    /* No ring and no words: the default tune, and nothing said after it. */
    knot_tool_rc_t rc = call("{\"op\":\"add\",\"when\":\"+10m\"}",
                             out, sizeof out);
    long got = read_file(KNOT_BEAT_FILE, sched, sizeof sched);
    probe("ring: the default tune sounds with no words",
          rc == KNOT_TOOL_DONE && got > 0 &&
          strstr(sched, "\"op\":\"ring\",\"name\":\"remind\"") != NULL &&
          strstr(sched, "\"text\"") == NULL);

    /* A named ring rides in the row. */
    remind_boot();
    rc = call("{\"op\":\"add\",\"when\":\"+10m\",\"ring\":\"alarm\"}",
              out, sizeof out);
    got = read_file(KNOT_BEAT_FILE, sched, sizeof sched);
    probe("ring: a named tune rides in the row",
          rc == KNOT_TOOL_DONE && strstr(sched, "\"name\":\"alarm\"") != NULL);

    /* A ring with words: the tune, then the words. */
    remind_boot();
    rc = call("{\"op\":\"add\",\"when\":\"+10m\",\"ring\":\"call\","
              "\"text\":\"pick up\"}", out, sizeof out);
    got = read_file(KNOT_BEAT_FILE, sched, sizeof sched);
    probe("ring: the words follow the named tune",
          rc == KNOT_TOOL_DONE && strstr(sched, "\"name\":\"call\"") != NULL &&
          strstr(sched, "\"text\":\"pick up\"") != NULL);

    /* A tune that is not one of the five is refused at add. */
    remind_boot();
    rc = call("{\"op\":\"add\",\"when\":\"+10m\",\"ring\":\"siren\"}",
              out, sizeof out);
    probe("ring: an unknown tune is refused",
          rc == KNOT_TOOL_FAILED && strstr(out, "ring") != NULL);
}

/* ---- one hour, not three ---- */

static void the_hours_are_exclusive(void)
{
    remind_boot();
    char out[512];

    knot_tool_rc_t rc = call("{\"op\":\"add\",\"text\":\"x\"}", out, sizeof out);

    probe("add: no hour is refused", rc == KNOT_TOOL_FAILED);

    rc = call("{\"op\":\"add\",\"when\":\"+10m\",\"at\":\"2026-11-24 09:00\","
              "\"text\":\"x\"}", out, sizeof out);
    probe("add: two hours are refused", rc == KNOT_TOOL_FAILED);
}

static void no_clock_is_no_reminder(void)
{
    remind_boot();
    knot_host_clock_none(true);
    char out[512];

    knot_tool_rc_t rc = call("{\"op\":\"add\",\"when\":\"+10m\",\"text\":\"x\"}",
                             out, sizeof out);

    probe("add: no fix is refused", rc == KNOT_TOOL_FAILED &&
          strstr(out, "clock") != NULL);

    knot_host_clock_none(false);
}

/* ---- the id finds and drops one row, and the state moves with it ---- */

static void cancel_drops_the_row_and_its_anchor(void)
{
    remind_boot();

    const char *sched =
        "once 1793841000 voice {\"op\":\"say\",\"text\":\"first\",\"id\":\"r111\"}\n"
        "once 1793842000 voice {\"op\":\"say\",\"text\":\"second\",\"id\":\"r222\"}\n";
    const char *state = "0 100\n1 200\n";

    knot_file_write(KNOT_BEAT_FILE, sched, strlen(sched));
    knot_file_write(KNOT_BEAT_STATE, state, strlen(state));
    knot_beat_reload();

    char out[512];
    knot_tool_rc_t rc = call("{\"op\":\"cancel\",\"id\":\"r111\"}", out, sizeof out);

    char now_sched[512];
    char now_state[512];
    long slen = read_file(KNOT_BEAT_FILE, now_sched, sizeof now_sched);
    long tlen = read_file(KNOT_BEAT_STATE, now_state, sizeof now_state);

    probe("cancel: the named row answers", rc == KNOT_TOOL_DONE && slen > 0);
    probe("cancel: the row itself is gone",
          strstr(now_sched, "r111") == NULL && strstr(now_sched, "r222") != NULL);
    probe("cancel: the later anchor moves down with its row",
          tlen > 0 && strstr(now_state, "0 200") != NULL &&
          strstr(now_state, "1 200") == NULL);

    rc = call("{\"op\":\"cancel\",\"id\":\"r111\"}", out, sizeof out);
    probe("cancel: an id that is not there is refused",
          rc == KNOT_TOOL_FAILED && strstr(out, "r111") != NULL);
}

static void cancel_of_the_middle_row_keeps_both_sides(void)
{
    remind_boot();

    const char *sched =
        "once 1793841000 voice {\"op\":\"say\",\"text\":\"a\",\"id\":\"r1\"}\n"
        "once 1793842000 voice {\"op\":\"say\",\"text\":\"b\",\"id\":\"r2\"}\n"
        "once 1793843000 voice {\"op\":\"say\",\"text\":\"c\",\"id\":\"r3\"}\n";
    const char *state = "0 10\n1 20\n2 30\n";

    knot_file_write(KNOT_BEAT_FILE, sched, strlen(sched));
    knot_file_write(KNOT_BEAT_STATE, state, strlen(state));
    knot_beat_reload();

    char out[512];
    (void)call("{\"op\":\"cancel\",\"id\":\"r2\"}", out, sizeof out);

    char now_state[512];
    long tlen = read_file(KNOT_BEAT_STATE, now_state, sizeof now_state);

    probe("cancel: the middle row leaves the sides",
          strstr(now_state, "0 10") != NULL && strstr(now_state, "1 30") != NULL &&
          strstr(now_state, "20") == NULL);

    char now_sched[512];
    (void)read_file(KNOT_BEAT_FILE, now_sched, sizeof now_sched);
    probe("cancel: the middle row is gone from the schedule",
          strstr(now_sched, "r2") == NULL && strstr(now_sched, "r1") != NULL &&
          strstr(now_sched, "r3") != NULL);
    (void)tlen;
}

/* ---- the list reads the schedule back ---- */

static void list_reads_the_reminders_back(void)
{
    remind_boot();
    char out[512];

    (void)call("{\"op\":\"add\",\"when\":\"+10m\",\"text\":\"drink\"}", out,
               sizeof out);

    size_t used = 0;
    knot_tool_rc_t rc = knot_remind_run("{\"op\":\"list\"}", 15, out, sizeof out,
                                        &used);

    probe("list: the reminder is read back", rc == KNOT_TOOL_DONE && used > 0);
    probe("list: the id and the words are in the answer",
          strstr(out, "r1793840400") != NULL && strstr(out, "drink") != NULL);

    remind_boot();
    rc = knot_remind_run("{\"op\":\"list\"}", 15, out, sizeof out, &used);
    probe("list: an empty schedule says so", rc == KNOT_TOOL_DONE &&
          strstr(out, "no reminders") != NULL);
}

int main(void)
{
    a_gap_becomes_a_once_row();
    a_local_hour_becomes_the_right_epoch();
    a_daily_row_is_a_local_hour();
    the_ring_names_the_event();
    the_hours_are_exclusive();
    no_clock_is_no_reminder();
    cancel_drops_the_row_and_its_anchor();
    cancel_of_the_middle_row_keeps_both_sides();
    list_reads_the_reminders_back();

    if (g_failures) {
        fprintf(stderr, "remind: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("remind: %u checks passed\n", g_checks);
    return 0;
}
