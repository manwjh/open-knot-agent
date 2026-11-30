#include "knot_internal.h"
#include "tools/remindtool.h"

#include "knot/args.h"
#include "knot/beat.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "beat/beat_parse.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- civil-to-epoch: the one conversion the beat deliberately lacks ----
 *
 * The beat reads a local hour as a `daily HH:MM` and never turns it into an
 * epoch second; a one-off `at` has to be an epoch second, which is the shape a
 * person does not think in. The forward half of the calendar pair `now.c`
 * carries is written out here, by Howard Hinnant's era arithmetic, so the
 * board's own `at` never depends on `localtime`'s timezone table. */

static int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? -3 : 9)) + 2u) / 5u + (unsigned)d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;

    return era * 146097 + (int64_t)doe - 719468;
}

/* Exactly `n` digits at `*p`, as their value, advancing `*p`; -1 on anything
 * else. The fixed width is what keeps "2026-1-2" from reading as a date. */
static int digits(const char **p, int n)
{
    int v = 0;

    for (int i = 0; i < n; i++) {
        if (**p < '0' || **p > '9')
            return -1;
        v = v * 10 + (**p - '0');
        (*p)++;
    }
    return v;
}

/* ---- the three ways to name an hour ---- */

/* "+10m", "+90s", "+2h", "+1d", or bare seconds, into a gap in seconds. */
static bool parse_when(const char *s, long *out)
{
    const char *p = s;
    bool negative = false;
    long v = 0;

    if (*p == '+')
        p++;
    else if (*p == '-') {
        negative = true;
        p++;
    }

    if (*p < '0' || *p > '9')
        return false;

    while (*p >= '0' && *p <= '9') {
        if (v > 100000000)
            return false;
        v = v * 10 + (*p - '0');
        p++;
    }

    long mult = 1;

    if (*p == 's' || *p == 'm' || *p == 'h' || *p == 'd') {
        if (*p == 'm')
            mult = 60;
        else if (*p == 'h')
            mult = 3600;
        else if (*p == 'd')
            mult = 86400;
        p++;
    }
    if (*p != '\0')
        return false;

    *out = negative ? -v * mult : v * mult;
    return true;
}

/* "YYYY-MM-DD HH:MM", the board's local hour, into an epoch second. */
static bool parse_at(const char *s, int32_t offset_s, int64_t *out)
{
    const char *p = s;
    int y = digits(&p, 4);

    if (y < 0 || *p++ != '-')
        return false;
    int m = digits(&p, 2);

    if (m < 0 || *p++ != '-')
        return false;
    int d = digits(&p, 2);

    if (d < 0 || *p++ != ' ')
        return false;
    int hh = digits(&p, 2);

    if (hh < 0 || *p++ != ':')
        return false;
    int mm = digits(&p, 2);

    if (mm < 0 || *p != '\0')
        return false;

    if (m < 1 || m > 12 || d < 1 || d > 31 || hh > 23 || mm > 59)
        return false;

    *out = days_from_civil(y, m, d) * 86400 + (int64_t)hh * 3600 +
           (int64_t)mm * 60 - offset_s;
    return true;
}

/* "HH:MM" into minutes since midnight, or -1. */
static int parse_daily(const char *s)
{
    const char *p = s;
    int hh = digits(&p, 2);

    if (hh < 0 || *p++ != ':')
        return -1;
    int mm = digits(&p, 2);

    if (mm < 0 || *p != '\0')
        return -1;

    return hh > 23 || mm > 59 ? -1 : hh * 60 + mm;
}

/* The day mask a `daily` row may carry: names, ranges, lists, or `*`. */
static bool days_ok(const char *s)
{
    if (!s || !s[0])
        return false;

    for (const char *p = s; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || *p == '*' || *p == ',' || *p == '-'))
            return false;
    return true;
}

/* The ringtone a reminder sounds at its hour. The five names are the same five
 * the voice tool's `ring` verb takes; a name outside them is refused at `add`
 * rather than found missing at the hour. */
static bool ring_ok(const char *s)
{
    return strcmp(s, "alarm") == 0 || strcmp(s, "remind") == 0 ||
           strcmp(s, "notify") == 0 || strcmp(s, "warn") == 0 ||
           strcmp(s, "call") == 0;
}

/* ---- the row a reminder becomes ----
 *
 * A reminder is a `voice` row whose arguments carry the tool's own id, so
 * `list` can read the words back and `cancel` can find the one row to drop
 * without borrowing the schedule's row-number identity. `voice` never reads
 * the id - it rings and says the `text` and leaves the rest - so the extra
 * field costs the firing nothing.
 *
 * The row asks the `ring` verb: the board sounds the named tune out of its own
 * sine table, so an alarm rings on a board with no card and no file. When the
 * reminder has words, they follow the tune. A reminder with no words is the
 * tune alone. */

static int compose_args(char *args, size_t cap, int64_t id_epoch,
                        const char *ring, const char *text)
{
    static const char pre[] = "{\"op\":\"ring\",\"name\":\"";
    size_t at = 0;
    size_t plen = sizeof pre - 1;
    size_t rlen = strlen(ring);

    if (plen + rlen + 1 >= cap)
        return -1;

    memcpy(args + at, pre, plen);
    at += plen;

    memcpy(args + at, ring, rlen);
    at += rlen;
    args[at++] = '"';

    if (text && text[0]) {
        static const char mid[] = ",\"text\":\"";
        size_t mlen = sizeof mid - 1;

        if (at + mlen >= cap)
            return -1;
        memcpy(args + at, mid, mlen);
        at += mlen;

        size_t room = cap - at;
        size_t esc = knot_escape(args + at, room, text, strlen(text));

        if (esc >= room)
            return -1;
        at += esc;
        if (at + 1 >= cap)
            return -1;
        args[at++] = '"';
    }

    int n = snprintf(args + at, cap - at, ",\"id\":\"r%lld\"}",
                     (long long)id_epoch);

    if (n < 0 || (size_t)n >= cap - at)
        return -1;
    return (int)(at + (size_t)n);
}

static int compose_once(char *line, size_t cap, int64_t at, int64_t id_epoch,
                        const char *ring, const char *text)
{
    char args[KNOT_BEAT_ARGS + 1];
    int alen = compose_args(args, sizeof args, id_epoch, ring, text);

    if (alen < 0)
        return -1;

    int n = snprintf(line, cap, "once %lld voice %s\n", (long long)at, args);

    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}

static int compose_daily(char *line, size_t cap, int mod, const char *days,
                         int64_t id_epoch, const char *ring, const char *text)
{
    char args[KNOT_BEAT_ARGS + 1];
    int alen = compose_args(args, sizeof args, id_epoch, ring, text);

    if (alen < 0)
        return -1;

    int n;

    if (days && days[0])
        n = snprintf(line, cap, "daily %02d:%02d %s voice %s\n", mod / 60,
                     mod % 60, days, args);
    else
        n = snprintf(line, cap, "daily %02d:%02d voice %s\n", mod / 60,
                     mod % 60, args);

    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}

/* ---- the volume: read, then write the whole file back -------------------- */

static long read_whole(const char *path, char *buf, size_t cap)
{
    knot_file_t *f = knot_file_open(path);

    if (!f)
        return -1;

    long size = knot_file_size(f);
    long got = size < 0 ? -1 : knot_file_read(f, 0, buf, cap);

    knot_file_close(f);
    return got;
}

/* Append one row to the schedule and read it back in, so the beat starts seeing
 * it at the next step without a reset. The whole file is written, never appended
 * to: the new row goes after a newline whether the last line ended in one or
 * not, and a power cut leaves the old file or the new one, not a half row. */
static bool add_row(const char *line, size_t line_len)
{
    char old[KNOT_BEAT_FILE_MAX + 1];
    char fresh[KNOT_BEAT_FILE_MAX + 128];
    long olen = read_whole(KNOT_BEAT_FILE, old, sizeof old);

    if (olen < 0)
        olen = 0;
    if ((size_t)olen + line_len > KNOT_BEAT_FILE_MAX)
        return false;

    size_t used = 0;

    if (olen > 0) {
        memcpy(fresh, old, (size_t)olen);
        used = (size_t)olen;
        if (fresh[used - 1] != '\n')
            fresh[used++] = '\n';
    }
    memcpy(fresh + used, line, line_len);
    used += line_len;

    if (knot_file_write(KNOT_BEAT_FILE, fresh, used) != (long)used)
        return false;

    knot_beat_reload();
    return true;
}

/* Whether a parsed row is a reminder with this id: a voice row whose arguments
 * name the id the tool wrote. */
static bool row_has_id(const char *args, size_t len, const char *id)
{
    char got[24];

    return knot_arg_text(args, len, "id", got, sizeof got) == KNOT_ARG_OK &&
           strcmp(got, id) == 0;
}

/* ---- the three verbs ---- */

static knot_tool_rc_t op_add(char *out, size_t cap, size_t *used,
                             const char *args, size_t len)
{
    char when[32], at[24], daily[8], days[16], text[56], ring[16] = "remind";

    bool has_when = knot_arg_text(args, len, "when", when, sizeof when) ==
                    KNOT_ARG_OK;
    bool has_at = knot_arg_text(args, len, "at", at, sizeof at) == KNOT_ARG_OK;
    bool has_daily = knot_arg_text(args, len, "daily", daily, sizeof daily) ==
                     KNOT_ARG_OK;
    knot_arg_t text_rc = knot_arg_text(args, len, "text", text, sizeof text);
    knot_arg_t days_rc = knot_arg_text(args, len, "days", days, sizeof days);
    knot_arg_t ring_rc = knot_arg_text(args, len, "ring", ring, sizeof ring);

    if (text_rc == KNOT_ARG_LONG)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                          "text is too long for a reminder");
    if (text_rc != KNOT_ARG_OK)
        text[0] = '\0';

    if (days_rc == KNOT_ARG_LONG)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "days is too long");
    if (days_rc != KNOT_ARG_OK)
        days[0] = '\0';

    if (ring_rc == KNOT_ARG_LONG)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "ring is too long");
    if (ring_rc == KNOT_ARG_OK && !ring_ok(ring))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                          "no ring %s: alarm, remind, notify, warn or call",
                          ring);

    int forms = (has_when ? 1 : 0) + (has_at ? 1 : 0) + (has_daily ? 1 : 0);

    if (forms != 1)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                          "name one hour: when, at or daily");

    int64_t now;

    if (!knot_time_epoch(&now) || now <= 0)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                          "no clock: a reminder needs an hour");

    if (knot_beat_count() >= (int)KNOT_BEAT_ENTRIES)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                          "the schedule is full (%u rows)",
                          (unsigned)KNOT_BEAT_ENTRIES);

    int32_t offset = (int32_t)knot_local_offset() * 60;
    char line[KNOT_BEAT_ARGS + 64];
    int n;
    int64_t point = 0;   /* the epoch a once row fires at */
    int mod = -1;        /* the local minute a daily row fires at */

    if (has_when) {
        long sec = 0;

        if (!parse_when(when, &sec) || sec <= 0)
            return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                              "when does not read as a gap: +10m, +90s, +2h, "
                              "+1d, or seconds");
        point = now + sec;
        n = compose_once(line, sizeof line, point, now, ring, text);
        if (n < 0)
            return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                              "text is too long for a reminder");
    } else if (has_at) {
        if (!parse_at(at, offset, &point))
            return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                              "at does not read as YYYY-MM-DD HH:MM (the "
                              "board's local hour)");
        if (point <= now)
            return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                              "that hour is already past");
        n = compose_once(line, sizeof line, point, now, ring, text);
        if (n < 0)
            return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                              "text is too long for a reminder");
    } else {
        mod = parse_daily(daily);

        if (mod < 0)
            return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                              "daily does not read as HH:MM");
        if (days[0] && !days_ok(days))
            return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                              "days does not read as a day mask: mon-fri, "
                              "sat,sun or *");
        n = compose_daily(line, sizeof line, mod, days, now, ring, text);
        if (n < 0)
            return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                              "text is too long for a reminder");
    }

    if (!add_row(line, (size_t)n))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                          "the schedule would not take the row");

    if (has_daily)
        return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                          "added r%lld daily %s%s: %s", (long long)now, daily,
                          days[0] ? " " : "", text[0] ? text : ring);

    char iso[40];

    knot_time_iso(point, true, knot_local_offset(), iso, sizeof iso);
    return knot_reply(out, cap, used, KNOT_TOOL_DONE, "added r%lld at %s: %s",
                      (long long)now, iso, text[0] ? text : ring);
}

static knot_tool_rc_t op_list(char *out, size_t cap, size_t *used,
                              const char *args, size_t len)
{
    (void)args;
    (void)len;

    int n = knot_beat_count();
    int32_t offset = knot_local_offset();
    size_t at = 0;
    int shown = 0;

    for (int i = 0; i < n; i++) {
        if (strcmp(knot_beat_row_tool(i), "voice") != 0)
            continue;

        const char *row_args = knot_beat_row_text(i);
        char id[24], text[56];

        if (knot_arg_text(row_args, strlen(row_args), "id", id, sizeof id) !=
            KNOT_ARG_OK)
            continue;
        if (knot_arg_text(row_args, strlen(row_args), "text", text, sizeof text) !=
            KNOT_ARG_OK)
            text[0] = '\0';

        int64_t due = knot_beat_next_due(i);
        char iso[40];

        if (due > 0)
            knot_time_iso(due, true, offset, iso, sizeof iso);
        else
            iso[0] = '\0';

        int wrote = snprintf(out + at, cap - at, "%s %s %s\n", id,
                             iso[0] ? iso : "-", text);

        if (wrote < 0 || (size_t)wrote >= cap - at)
            break;
        at += (size_t)wrote;
        shown++;
    }

    if (shown == 0)
        return knot_reply(out, cap, used, KNOT_TOOL_DONE, "no reminders");

    *used = at;
    return KNOT_TOOL_DONE;
}

static knot_tool_rc_t op_cancel(char *out, size_t cap, size_t *used,
                                const char *args, size_t len)
{
    char id[24];

    if (knot_arg_text(args, len, "id", id, sizeof id) != KNOT_ARG_OK)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                          "cancel needs the reminder's id");

    char sched[KNOT_BEAT_FILE_MAX + 1];
    char state[KNOT_BEAT_FILE_MAX + 1];
    long slen = read_whole(KNOT_BEAT_FILE, sched, sizeof sched);
    long tlen = read_whole(KNOT_BEAT_STATE, state, sizeof state);

    if (slen <= 0)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "no reminders");

    /* Walk the schedule lines, counting the rows the beat counts, and stop at
     * the reminder whose id matches. The row's index among the rows is what the
     * state file anchors, so it is read in the same pass. */
    const char *p = sched;
    const char *end = sched + slen;
    int row = 0;
    long target_off = -1;
    long target_len = 0;
    int target_row = -1;

    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t line_len = nl ? (size_t)(nl - p) : (size_t)(end - p);
        const char *why = NULL;
        knot_beat_row_t r;

        if (knot_beat_parse(p, line_len, &r, &why) == KNOT_BEAT_LINE_OK) {
            if (strcmp(r.tool, "voice") == 0 &&
                row_has_id(r.args, r.args_len, id)) {
                target_off = (long)(p - sched);
                target_len = (long)line_len + (nl ? 1 : 0);
                target_row = row;
                break;
            }
            row++;
        }
        p = nl ? nl + 1 : end;
    }

    if (target_off < 0)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "no reminder %s", id);

    /* The schedule without that row. */
    char fresh[KNOT_BEAT_FILE_MAX + 1];
    size_t fused = 0;

    memcpy(fresh, sched, (size_t)target_off);
    fused = (size_t)target_off;
    memcpy(fresh + fused, sched + target_off + target_len,
           (size_t)(slen - target_off - target_len));
    fused += (size_t)(slen - target_off - target_len);

    /* The state without that row's anchor: every anchor after it moves down
     * one, so the index each anchor names still means the same row. */
    char fstate[KNOT_BEAT_FILE_MAX + 1];
    size_t sused = 0;

    if (tlen > 0) {
        const char *sp = state;
        const char *send = state + tlen;

        while (sp < send && sused < sizeof fstate) {
            const char *nl = memchr(sp, '\n', (size_t)(send - sp));
            const char *line_end = nl ? nl : send;
            const char *q = sp;
            int idx = 0;
            bool any = false;

            while (q < line_end && *q >= '0' && *q <= '9') {
                idx = idx * 10 + (*q - '0');
                q++;
                any = true;
            }
            if (!any)
                goto next_state;

            while (q < line_end && (*q == ' ' || *q == '\t'))
                q++;

            long long epoch = 0;
            bool any2 = false;

            while (q < line_end && *q >= '0' && *q <= '9') {
                epoch = epoch * 10 + (*q - '0');
                q++;
                any2 = true;
            }
            if (!any2)
                goto next_state;

            if (idx == target_row)
                goto next_state;

            if (idx > target_row)
                idx--;

            int wrote = snprintf(fstate + sused, sizeof fstate - sused,
                                 "%d %lld\n", idx, epoch);

            if (wrote < 0 || (size_t)wrote >= sizeof fstate - sused)
                break;
            sused += (size_t)wrote;

        next_state:
            sp = nl ? nl + 1 : send;
        }
    }

    if (knot_file_write(KNOT_BEAT_FILE, fresh, fused) != (long)fused ||
        knot_file_write(KNOT_BEAT_STATE, fstate, sused) != (long)sused)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                          "the schedule would not take the change");

    knot_beat_reload();
    return knot_reply(out, cap, used, KNOT_TOOL_DONE, "cancelled %s", id);
}

/* ---- the table and the entry points ---- */

static const knot_op_t OPS[] = {
    { "add",    op_add,    true },
    { "list",   op_list,   true },
    { "cancel", op_cancel, true },
    { NULL, NULL, false },
};

const knot_op_t *knot_remind_ops(size_t *count)
{
    if (count)
        *count = (sizeof OPS / sizeof OPS[0]) - 1u;
    return OPS;
}

knot_tool_rc_t knot_remind_run(const char *args, size_t len, char *out,
                               size_t cap, size_t *used)
{
    knot_lock();
    knot_tool_rc_t rc = knot_op_dispatch(OPS, args, len, out, cap, used);
    knot_unlock();

    return rc;
}

knot_tool_rc_t knot_remind_start(const knot_args_t *args, void *ctx)
{
    char out[KNOT_REMIND_TEXT_MAX];
    size_t used = 0;

    (void)ctx;

    knot_tool_rc_t rc = knot_remind_run(args->json, args->len, out, sizeof out,
                                        &used);

    if (used > 0)
        knot_tool_emit(out, used);

    return rc;
}
