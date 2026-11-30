#include "beat_parse.h"

#include <string.h>

/* A tool name is what `knot_tools_find` matches, and the model's own names use
 * the same alphabet: an underscore is the only character that is not a letter or
 * a digit. */
static bool name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

static bool digit(char c)
{
    return c >= '0' && c <= '9';
}

/* A run of digits, and at least one: "every 0m" is a schedule that never ends and
 * an empty field is not zero. */
static bool number(const char *s, size_t len, uint32_t *out)
{
    if (len == 0 || len > 10)
        return false;

    uint32_t v = 0;

    for (size_t i = 0; i < len; i++) {
        if (!digit(s[i]))
            return false;

        /* Ten digits can name more than a uint32 holds: 9,999,999,999 wraps to
         * 1,410,065,407, which is a real epoch in 2014 - a row accepted as a
         * time in the past rather than refused as a typo. Checked while it
         * accumulates, so a number is either the one written or an error. */
        const uint32_t d = (uint32_t)(s[i] - '0');

        if (v > (UINT32_MAX - d) / 10u)
            return false;
        v = v * 10u + d;
    }

    *out = v;
    return true;
}

static int weekday_bit(const char *s, size_t len)
{
    static const char *const names[7] = { "mon", "tue", "wed", "thu",
                                          "fri", "sat", "sun" };

    if (len != 3)
        return -1;

    for (int i = 0; i < 7; i++)
        if (memcmp(s, names[i], 3) == 0)
            return i;

    return -1;
}

/* A day set: `*`, one name, a range, or a comma-separated list of those. The
 * whole word has to read as a set, which is what keeps a tool name out of this
 * position. */
static bool days(const char *s, size_t len, uint8_t *mask)
{
    if (len == 0)
        return false;
    if (len == 1 && s[0] == '*') {
        *mask = 0;
        return true;
    }

    uint8_t out = 0;
    size_t at = 0;

    while (at < len) {
        size_t end = at;

        while (end < len && s[end] != ',')
            end++;

        const char *part = s + at;
        size_t part_len = end - at;
        const char *dash = memchr(part, '-', part_len);
        int from;
        int to;

        if (dash) {
            from = weekday_bit(part, (size_t)(dash - part));
            to = weekday_bit(dash + 1, part_len - (size_t)(dash - part) - 1);
        } else {
            /* A range is two names and nothing else: `1-5` is refused rather
             * than half understood. */
            from = to = weekday_bit(part, part_len);
        }

        if (from < 0 || to < 0)
            return false;

        for (int d = from;; d = (d + 1) % 7) {
            out = (uint8_t)(out | (1u << d));
            if (d == to)
                break;
        }

        at = end + 1;
    }

    *mask = out;
    return true;
}

/* `HH:MM`, the board's local hour. A minute past the day and an hour past the
 * clock are refused here rather than wrapped, because a wrap would quietly run
 * the row at a time nobody named. */
static bool clock_time(const char *s, size_t len, uint16_t *minute_of_day)
{
    uint32_t hour;
    uint32_t minute;

    if (len != 5 || s[2] != ':' || !digit(s[0]) || !digit(s[1]) ||
        !digit(s[3]) || !digit(s[4]))
        return false;

    hour = (uint32_t)(s[0] - '0') * 10u + (uint32_t)(s[1] - '0');
    minute = (uint32_t)(s[3] - '0') * 10u + (uint32_t)(s[4] - '0');

    if (hour > 23u || minute > 59u)
        return false;

    *minute_of_day = (uint16_t)(hour * 60u + minute);
    return true;
}

/* The next word: leading spaces skipped, and the answer is where it ends. */
static bool word(const char **p, const char *end, const char **out, size_t *len)
{
    while (*p < end && (**p == ' ' || **p == '\t'))
        (*p)++;

    if (*p == end)
        return false;

    *out = *p;
    while (*p < end && **p != ' ' && **p != '\t')
        (*p)++;

    *len = (size_t)(*p - *out);
    return true;
}

/* Whatever follows the tool name, verbatim and trimmed. A row that names no
 * arguments is the empty object, because a tool's start reads the bytes it is
 * given and an empty string is not one. */
static bool arguments(const char *p, const char *end, knot_beat_row_t *out,
                      const char **why)
{
    while (p < end && (*p == ' ' || *p == '\t'))
        p++;

    size_t len = (size_t)(end - p);

    if (len == 0) {
        memcpy(out->args, "{}", 3);
        out->args_len = 2;
        return true;
    }

    if (p[0] != '{') {
        if (why) *why = "the arguments are not a JSON object";
        return false;
    }
    if (len > KNOT_BEAT_ARGS) {
        if (why) *why = "the arguments are longer than a schedule row may carry";
        return false;
    }

    memcpy(out->args, p, len);
    out->args[len] = '\0';
    out->args_len = (uint16_t)len;
    return true;
}

static bool tool_name(const char *p, size_t len, knot_beat_row_t *out,
                      const char **why)
{
    if (len == 0 || len > KNOT_NAME_MAX) {
        if (why) *why = "the tool name is empty or too long";
        return false;
    }

    for (size_t i = 0; i < len; i++) {
        if (!name_char(p[i])) {
            if (why) *why = "the tool name has a character a tool name cannot have";
            return false;
        }
    }

    memcpy(out->tool, p, len);
    out->tool[len] = '\0';
    return true;
}

/* The day set a `daily` row may carry before its tool name. Absent is every
 * day; a word that is not a set belongs to the tool, so the read is put back. */
static bool optional_days(const char **p, const char *end, uint8_t *mask)
{
    const char *save = *p;
    const char *w;
    size_t len;
    uint8_t set;

    if (!word(p, end, &w, &len) || !days(w, len, &set)) {
        *p = save;
        return false;
    }

    *mask = set;
    return true;
}

knot_beat_line_t knot_beat_parse(const char *line, size_t len, knot_beat_row_t *out,
                                 const char **why)
{
    static const char *const bad_kind = "the first word is not once, every or daily";

    const char *p = line;
    const char *w;
    size_t wlen;

    if (why)
        *why = NULL;

    while (len && (line[len - 1] == '\r' || line[len - 1] == ' ' ||
                   line[len - 1] == '\t'))
        len--;

    const char *end = line + len;

    memset(out, 0, sizeof *out);

    if (!word(&p, end, &w, &wlen) || w[0] == '#')
        return KNOT_BEAT_LINE_BLANK;

    if (wlen == 4 && memcmp(w, "once", 4) == 0) {
        uint32_t at;

        out->entry.kind = KNOT_BEAT_ONCE;

        if (!word(&p, end, &w, &wlen) || !number(w, wlen, &at)) {
            if (why) *why = "once needs an epoch second";
            return KNOT_BEAT_LINE_BAD;
        }
        out->entry.at = (int64_t)at;
    } else if (wlen == 5 && memcmp(w, "every", 5) == 0) {
        uint32_t minutes;

        out->entry.kind = KNOT_BEAT_EVERY;

        /* The `m` is not decoration: a bare number would leave the unit to a
         * comment, and a schedule whose unit is a guess is a schedule that fires
         * sixty times too often. */
        if (!word(&p, end, &w, &wlen) || wlen < 2 || w[wlen - 1] != 'm' ||
            !number(w, wlen - 1, &minutes) || minutes == 0 || minutes > 1440) {
            if (why) *why = "every needs a period in minutes, as `30m`";
            return KNOT_BEAT_LINE_BAD;
        }
        out->entry.every_minutes = (uint16_t)minutes;
    } else if (wlen == 5 && memcmp(w, "daily", 5) == 0) {
        out->entry.kind = KNOT_BEAT_DAILY;

        if (!word(&p, end, &w, &wlen) ||
            !clock_time(w, wlen, &out->entry.minute_of_day)) {
            if (why) *why = "daily needs a local time, as `09:00`";
            return KNOT_BEAT_LINE_BAD;
        }

        uint8_t mask = 0;

        if (optional_days(&p, end, &mask))
            out->entry.weekdays = mask;
    } else {
        if (why) *why = bad_kind;
        return KNOT_BEAT_LINE_BAD;
    }

    if (!word(&p, end, &w, &wlen) || !tool_name(w, wlen, out, why)) {
        if (why && !*why) *why = "the row names no tool";
        return KNOT_BEAT_LINE_BAD;
    }

    return arguments(p, end, out, why) ? KNOT_BEAT_LINE_OK : KNOT_BEAT_LINE_BAD;
}
