#include "knot/beat.h"

#include "beat_parse.h"

#include "knot/settings.h"
#include "knot/store.h"
#include "knot/time.h"
#include "knot_internal.h"

#include <stdio.h>
#include <string.h>

/* The schedule as it was read at boot, and how far each row has got. A row's
 * identity is its position in the file: `state.txt` names an index, so a row
 * inserted above another takes over the anchor of the one below it. That is the
 * price of a schedule a person edits with the same file tool as everything else,
 * and it is paid once, at boot, instead of by a key the row would have to carry
 * in every line. */
static knot_beat_row_t g_rows[KNOT_BEAT_ENTRIES];
static int64_t g_fired[KNOT_BEAT_ENTRIES];
static uint8_t g_rows_n;
static bool g_on;

/* The epoch of the last look. Bucketed by the period rather than advanced by it:
 * a board whose loop is slow would otherwise fall a second further behind on
 * every tick. */
static int64_t g_ticked;

/* The row whose tool is in flight, or -1, and when it started, so the tool's own
 * deadline has something to measure from. */
static int g_running = -1;
static uint32_t g_started;

/* The tool's words, which are logged and then dropped. A schedule row has no
 * answer to carry: the tool's own record is the trace of what it did. */
static char g_result[KNOT_BEAT_WORDS + 1];
static uint16_t g_result_len;

/* One file's worth of text. Large enough for the schedule at its widest, and
 * read whole because a row split across two reads is a row nobody can see was
 * cut. */
static char g_text[KNOT_BEAT_FILE_MAX + 1];

/* The schedule as it was read, kept whole so a spent `once` row can be removed
 * and the rest written back without losing a comment, a blank line or a
 * weekday's spelling. Each row's slice of it is named beside the row, because a
 * row's identity on the volume is still its position. */
static char g_raw[KNOT_BEAT_FILE_MAX + 1];
static uint16_t g_raw_len;
static uint16_t g_row_off[KNOT_BEAT_ENTRIES];

/* The first line the last read refused, with its reason. A caller that reads the
 * schedule on demand gets the row count and this, because "0 rows" alone leaves
 * it guessing which line it wrote wrong. */
static char g_refused[96];

static void refuse_line(unsigned line_no, const char *why)
{
    if (g_refused[0] != '\0')
        return;

    snprintf(g_refused, sizeof g_refused, "line %u: %s", line_no,
             why ? why : "unreadable");
}

/* A whole small file, and its length. `too_long` separates "no file" from "a file
 * this board will not read": the first is a board with no schedule, the second is
 * a person whose edit did not take. */
static long read_small(const char *path, char *out, size_t cap, bool *too_long)
{
    *too_long = false;

    knot_file_t *f = knot_file_open(path);

    if (!f)
        return -1;

    long size = knot_file_size(f);

    if (size < 0 || (size_t)size > cap) {
        knot_file_close(f);
        *too_long = true;
        return -1;
    }

    long got = knot_file_read(f, 0, out, (size_t)size);

    knot_file_close(f);

    if (got < 0)
        return -1;

    out[got] = '\0';
    return got;
}

static void load_schedule(void)
{
    bool too_long;
    long len = read_small(KNOT_BEAT_FILE, g_text, KNOT_BEAT_FILE_MAX, &too_long);

    g_rows_n = 0;
    g_on = false;
    g_raw_len = 0;
    g_refused[0] = '\0';

    if (too_long) {
        snprintf(g_refused, sizeof g_refused, "the file is longer than %u bytes",
                 (unsigned)KNOT_BEAT_FILE_MAX);
        knot_log(KNOT_LOG_WARN, "beat: %s is longer than %u bytes and was not read",
                 KNOT_BEAT_FILE, (unsigned)KNOT_BEAT_FILE_MAX);
        return;
    }
    if (len < 0)
        return;

    /* The file is kept whole beside the parsed rows: writing it back after a
     * once row is spent should not rewrite a comment or a weekday's spelling
     * from memory, because the file is the one thing a person reads. */
    memcpy(g_raw, g_text, (size_t)len);
    g_raw_len = (uint16_t)len;

    const char *p = g_text;
    const char *end = g_text + len;
    unsigned line_no = 0;

    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t line_len = nl ? (size_t)(nl - p) : (size_t)(end - p);
        const char *why = NULL;
        knot_beat_row_t row;

        line_no++;

        switch (knot_beat_parse(p, line_len, &row, &why)) {
        case KNOT_BEAT_LINE_OK:
            /* A row past the last one this build holds is refused in order, not
             * scattered: a schedule that half runs is worse to debug than one
             * that says which line it stopped at. */
            if (g_rows_n < KNOT_BEAT_ENTRIES) {
                g_row_off[g_rows_n] = (uint16_t)(p - g_text);
                g_rows[g_rows_n++] = row;
            } else {
                refuse_line(line_no, "only 8 rows may run");
                knot_log(KNOT_LOG_WARN, "beat: line %u: only %u rows may run",
                         line_no, (unsigned)KNOT_BEAT_ENTRIES);
            }
            break;
        case KNOT_BEAT_LINE_BAD:
            refuse_line(line_no, why);
            knot_log(KNOT_LOG_WARN, "beat: line %u: %s", line_no, why ? why : "unreadable");
            break;
        case KNOT_BEAT_LINE_BLANK:
            break;
        }

        p = nl ? nl + 1 : end;
    }

    g_on = g_rows_n > 0;
}

/* The next decimal at or after `p`, which advances past it. */
static bool read_decimal(const char **p, const char *end, int64_t *out)
{
    int64_t value = 0;

    while (*p < end && (**p == ' ' || **p == '\t'))
        (*p)++;

    const char *start = *p;

    while (*p < end && **p >= '0' && **p <= '9') {
        value = value * 10 + (**p - '0');
        (*p)++;
    }

    if (*p == start)
        return false;

    *out = value;
    return true;
}

/* The epoch each row last fired at, in row order. A number the beat needs across
 * a restart and the journal has no place for: the journal records what was said,
 * and a firing is a thing the board did on its own. */
static void load_state(void)
{
    for (uint8_t i = 0; i < KNOT_BEAT_ENTRIES; i++)
        g_fired[i] = 0;

    bool too_long;
    long len = read_small(KNOT_BEAT_STATE, g_text, KNOT_BEAT_FILE_MAX, &too_long);

    if (too_long) {
        knot_log(KNOT_LOG_WARN, "beat: %s is longer than %u bytes; every row starts fresh",
                 KNOT_BEAT_STATE, (unsigned)KNOT_BEAT_FILE_MAX);
        return;
    }
    if (len < 0)
        return;

    const char *p = g_text;
    const char *end = g_text + len;

    /* A line the file does not hold whole is the write that was cut: the rows
     * before it keep their anchors and the rest start fresh, which costs at most
     * one firing rather than the schedule. */
    while (p < end) {
        int64_t row = 0;
        int64_t epoch = 0;

        if (read_decimal(&p, end, &row) && row < KNOT_BEAT_ENTRIES &&
            read_decimal(&p, end, &epoch))
            g_fired[row] = epoch;

        const char *nl = memchr(p, '\n', (size_t)(end - p));

        if (!nl)
            break;
        p = nl + 1;
    }
}

/* A row is an index and an epoch second: twelve bytes at their widest, and room
 * for twice that so an epoch that grows cannot shorten the file. */
static void save_state(void)
{
    char text[KNOT_BEAT_ENTRIES * 24];
    size_t used = 0;

    for (uint8_t i = 0; i < g_rows_n; i++) {
        int n = snprintf(text + used, sizeof text - used, "%u %lld\n", (unsigned)i,
                         (long long)g_fired[i]);

        if (n < 0 || (size_t)n >= sizeof text - used)
            break;
        used += (size_t)n;
    }

    if (knot_file_write(KNOT_BEAT_STATE, text, used) != (long)used)
        knot_log(KNOT_LOG_WARN, "beat: the firings did not reach %s", KNOT_BEAT_STATE);
}

/* The schedule file, written back from the raw text with the spent rows gone.
 * It walks the bytes that were read line by line and drops only the rows named
 * in `spent_off`, so a comment, a blank line and a weekday's spelling all
 * survive the removal of a once row. */
static void save_schedule(const uint16_t *spent_off, uint8_t spent_n)
{
    char text[KNOT_BEAT_FILE_MAX + 1];
    size_t used = 0;
    uint16_t at = 0;

    while (at < g_raw_len) {
        uint16_t end = at;

        while (end < g_raw_len && g_raw[end] != '\n')
            end++;
        if (end < g_raw_len)
            end++; /* the newline travels with its row */

        bool drop = false;

        for (uint8_t s = 0; s < spent_n; s++) {
            if (spent_off[s] == at) {
                drop = true;
                break;
            }
        }

        if (!drop && used + (size_t)(end - at) <= sizeof text) {
            memcpy(text + used, g_raw + at, (size_t)(end - at));
            used += (size_t)(end - at);
        }
        at = end;
    }

    if (knot_file_write(KNOT_BEAT_FILE, text, used) != (long)used)
        knot_log(KNOT_LOG_WARN, "beat: the schedule did not reach %s", KNOT_BEAT_FILE);
}

/* One line of the account the beat keeps of itself: an epoch, a verb and the
 * row's tool, with the result's first line for `ok`. Appended, so the order is
 * the order things happened, and read back with `fs read beat/history.txt`. A
 * schedule that ran with nobody in the room still has a record worth reading. */
static void history(const char *verb, int64_t when, const char *tool,
                    const char *note, size_t note_len)
{
    char line[KNOT_BEAT_WORDS + 80];
    int n;

    if (note && note_len)
        n = snprintf(line, sizeof line, "%lld %s %s %.*s\n", (long long)when,
                     verb, tool, (int)note_len, note);
    else
        n = snprintf(line, sizeof line, "%lld %s %s\n", (long long)when, verb,
                     tool);

    if (n <= 0 || (size_t)n >= sizeof line)
        return;

    if (knot_file_append(KNOT_BEAT_HISTORY, line, (size_t)n) != n)
        knot_log(KNOT_LOG_WARN, "beat: the history did not reach %s",
                 KNOT_BEAT_HISTORY);
}

/* A once row that has been settled - fired or missed - is spent: it cannot run
 * again, so leaving it would spend one of the eight slots on a schedule nobody
 * needs. This is the beat's own housekeeping, not a person's edit: the firing's
 * account is already in the history file, so the row itself can go. */
static void reap_once(void)
{
    bool removed = false;
    uint8_t w = 0;
    uint16_t spent_off[KNOT_BEAT_ENTRIES];
    uint8_t spent_n = 0;

    for (uint8_t i = 0; i < g_rows_n; i++) {
        bool spent = g_rows[i].entry.kind == KNOT_BEAT_ONCE &&
                     g_rows[i].entry.at > 0 &&
                     g_fired[i] >= g_rows[i].entry.at;

        if (spent) {
            removed = true;
            if (spent_n < KNOT_BEAT_ENTRIES)
                spent_off[spent_n++] = g_row_off[i];
            knot_log(KNOT_LOG_INFO, "beat: %s is spent and leaves the schedule",
                     g_rows[i].tool);
            continue;
        }

        if (w != i) {
            g_rows[w] = g_rows[i];
            g_fired[w] = g_fired[i];
            g_row_off[w] = g_row_off[i];
        }
        w++;
    }

    if (!removed)
        return;

    g_rows_n = w;
    g_on = g_rows_n > 0;
    save_schedule(spent_off, spent_n);
    save_state();
}

/* What a row did, one line. A tool answers with a page and a log carries a line,
 * so what the first line holds is what the board says; a failure says so instead,
 * because a tool that failed quietly would read as one that found nothing. */
static void log_outcome(knot_tool_rc_t rc)
{
    const knot_beat_row_t *row = &g_rows[g_running];
    int64_t when = g_fired[g_running];

    if (rc == KNOT_TOOL_FAILED) {
        knot_log(KNOT_LOG_WARN, "beat: %s failed", row->tool);
        history("fail", when, row->tool, NULL, 0);
        return;
    }

    size_t line = 0;

    while (line < g_result_len && g_result[line] != '\n')
        line++;

    knot_log(KNOT_LOG_INFO, "beat: %s ok %.*s", row->tool, (int)line, g_result);
    history("ok", when, row->tool, g_result, line);
}

/* The row is done, whatever it said. The firing was written before the tool ran,
 * so a failure here costs the log line and nothing else: a row that fails every
 * time must not be retried every minute, for the same reason a failed seal waits
 * for new material. */
static void finish(knot_tool_rc_t rc)
{
    knot_tools_sink(NULL, 0, NULL, NULL, NULL);
    knot_tools_release();

    log_outcome(rc);
    g_running = -1;
}

/* Starts the row's tool. A claim held by a person's `call` is not a failure, it
 * is a later start, so nothing is recorded and the next step asks again.
 *
 * The firing goes into the state file before the tool starts, which makes the
 * schedule at most once: a cut during the run loses that run, and a run repeated
 * because the board came back is a side effect done twice with only the person
 * able to tell. */
static void fire(uint8_t index, int64_t due)
{
    const knot_beat_row_t *row = &g_rows[index];
    const knot_tool_t *tool = knot_tools_find(row->tool, strlen(row->tool));

    if (!tool) {
        knot_log(KNOT_LOG_WARN, "beat: %s names a tool this build does not offer",
                 row->tool);
        history("fail", due, row->tool, NULL, 0);
        g_fired[index] = due;
        save_state();
        return;
    }

    if (!knot_tools_claim())
        return;

    g_fired[index] = due;
    save_state();

    knot_args_t args = { row->args, row->args_len };

    g_result[0] = '\0';
    g_result_len = 0;

    /* The sink is the buffer beside it, not the cable's `tool` rows: the row's
     * answer is read by the log line that closes it, and a listener that was not
     * waiting for it would have to learn to tell one apart from the answer to its
     * own call. A cut answer is not marked here, because nothing reads it back. */
    knot_tools_sink(g_result, KNOT_BEAT_WORDS, &g_result_len, NULL, NULL);

    g_started = knot_time_mono_ms();
    g_running = (int)index;

    knot_log(KNOT_LOG_DEBUG, "beat: %s runs for row %u", row->tool, (unsigned)index);
    history("run", due, row->tool, NULL, 0);

    knot_tool_rc_t rc = tool->start(&args, NULL);

    if (rc != KNOT_TOOL_RUNNING)
        finish(rc);
}

/* One poll of the tool in flight. A tool past its deadline is a tool that failed
 * slowly: the note is what the log carries, and the core is given back rather
 * than held for a tool that is not going to answer. */
static void advance(void)
{
    const knot_beat_row_t *row = &g_rows[g_running];
    const knot_tool_t *tool = knot_tools_find(row->tool, strlen(row->tool));

    if (!tool || !tool->poll) {
        finish(KNOT_TOOL_DONE);
        return;
    }

    knot_tool_rc_t rc = tool->poll(NULL);

    if (rc != KNOT_TOOL_RUNNING) {
        finish(rc);
        return;
    }

    if (knot_time_mono_ms() - g_started < KNOT_TOOL_DEADLINE_MS)
        return;

    static const char note[] = " (the tool did not finish in time)";

    knot_tool_emit(note, sizeof note - 1);
    finish(KNOT_TOOL_FAILED);
}

/* One look at every row, run for the earliest due point among them so two rows
 * due at once keep the order they were written in. */
static void look(int64_t now)
{
    /* The hour a daily row names is the hour the clock shows, so the offset is
     * the one the clock uses: an explicit setting, else the board's own
     * default. Reading `time.utc_offset` directly turned every daily row UTC on
     * a board that never set one. */
    int32_t offset = (int32_t)knot_local_offset() * 60;

    /* Spent once rows leave the schedule before the rows are judged, so a slot
     * a finished alarm held is free for the next schedule a person writes. */
    reap_once();

    int best = -1;
    int64_t best_due = 0;
    bool changed = false;

    for (uint8_t i = 0; i < g_rows_n; i++) {
        int64_t due = 0;
        knot_beat_verdict_t verdict =
            knot_beat_check(&g_rows[i].entry, now, offset, g_fired[i],
                            KNOT_BEAT_GRACE_S, &due);

        switch (verdict) {
        case KNOT_BEAT_FIRE:
            if (best < 0 || due < best_due) {
                best = i;
                best_due = due;
            }
            break;
        case KNOT_BEAT_MISSED:
            /* Recorded so it is not offered again, and said out loud so a
             * schedule nobody is watching is still an account of itself. */
            knot_log(KNOT_LOG_WARN, "beat: %s was %lld s late and did not run",
                     g_rows[i].tool, (long long)(now - due));
            history("miss", due, g_rows[i].tool, NULL, 0);
            g_fired[i] = due;
            changed = true;
            break;
        case KNOT_BEAT_REWOUND:
            /* The clock went back under a row that had already fired ahead of
             * it. Clearing the anchor is the repair: the next look names a point
             * that has actually passed instead of waiting for real time to catch
             * up with a firing that never happened. */
            knot_log(KNOT_LOG_WARN, "beat: the clock went back; %s starts again",
                     g_rows[i].tool);
            g_fired[i] = 0;
            changed = true;
            break;
        case KNOT_BEAT_NOTHING:
            break;
        }
    }

    if (changed)
        save_state();

    if (best >= 0)
        fire((uint8_t)best, best_due);
}

/* Whether this look is the first of its minute. Buckets rather than sums, so a
 * slow loop does not walk the beat further behind on every tick. */
static bool minute_is_new(int64_t now)
{
    if (g_ticked != 0 && now / (int64_t)KNOT_BEAT_PERIOD_S ==
                            g_ticked / (int64_t)KNOT_BEAT_PERIOD_S)
        return false;

    g_ticked = now;
    return true;
}

void knot_beat_start(void)
{
    /* A start under a run that was already in flight gives the core back: the
     * claim is the beat's to return, and a boot that kept it would lock every
     * later caller out of the tool table. */
    if (g_running >= 0)
        knot_tools_release();

    g_running = -1;
    g_ticked = 0;

    load_schedule();
    load_state();

    if (g_on)
        knot_log(KNOT_LOG_INFO, "beat: %u rows from %s", (unsigned)g_rows_n,
                 KNOT_BEAT_FILE);
}

int knot_beat_reload(void)
{
    if (g_running >= 0)
        return -1;

    load_schedule();
    load_state();

    knot_log(KNOT_LOG_INFO, "beat: reloaded, %u rows", (unsigned)g_rows_n);
    return (int)g_rows_n;
}

const char *knot_beat_refused(void)
{
    return g_refused;
}

bool knot_beat_poll(void)
{
    if (!g_on)
        return false;

    if (g_running >= 0) {
        advance();
        return g_running >= 0;
    }

    /* A question is a person waiting and the schedule is not, so the core goes to
     * the person first and the row is looked at again on the next step. */
    if (knot_core.has_question)
        return false;

    int64_t now;

    /* No fix, no beat. A board that does not know the hour cannot run a nine
     * o'clock brief, and running it at boot would teach a person to distrust the
     * schedule rather than the clock. */
    if (!knot_time_epoch(&now) || now <= 0)
        return false;

    if (!minute_is_new(now))
        return false;

    look(now);
    return g_running >= 0;
}

/* ---- the schedule read back, for a surface that shows it ----------------- */

int knot_beat_count(void)
{
    return (int)g_rows_n;
}

int64_t knot_beat_next_due(int index)
{
    int64_t now;
    int64_t due = 0;

    if (index < 0 || index >= (int)g_rows_n)
        return 0;

    if (!knot_time_epoch(&now) || now <= 0)
        return 0;

    /* Same offset the clock uses; see `look`. */
    int32_t offset = (int32_t)knot_local_offset() * 60;

    if (!knot_beat_next(&g_rows[index].entry, now, offset, g_fired[index], &due))
        return 0;

    return due;
}

const char *knot_beat_row_tool(int index)
{
    return index >= 0 && index < (int)g_rows_n ? g_rows[index].tool : "";
}

const char *knot_beat_row_text(int index)
{
    return index >= 0 && index < (int)g_rows_n ? g_rows[index].args : "";
}

/* The firing account's tail, the newest records last. The file grows without a
 * bound, so a page reads only the last `cap` bytes and drops the half-line the
 * cut landed on. */
int knot_beat_history(char *out, size_t cap)
{
    knot_file_t *f;
    long size;
    long off;
    long got;

    if (!out || cap == 0)
        return 0;

    f = knot_file_open(KNOT_BEAT_HISTORY);
    if (!f)
        return 0;

    size = knot_file_size(f);
    if (size <= 0) {
        knot_file_close(f);
        return 0;
    }

    off = size > (long)cap ? size - (long)cap : 0;
    got = knot_file_read(f, off, out, cap);
    knot_file_close(f);

    if (got <= 0)
        return 0;

    /* The first bytes may be half a record; start at the first whole line. */
    if (off > 0) {
        const char *nl = memchr(out, '\n', (size_t)got);

        if (nl) {
            size_t skip = (size_t)(nl - out) + 1u;

            memmove(out, nl + 1, (size_t)got - skip);
            got -= (long)skip;
        }
    }

    return (int)got;
}
