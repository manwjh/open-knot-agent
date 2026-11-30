#include "knot/clue.h"

#include "knot/board_config.h"
#include "knot/card.h"
#include "knot/log.h"
#include "knot/store.h"

#include <stdio.h>
#include <string.h>

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

/* One list on the card. The prompt shows the tail; the file keeps more, so a
 * turn that needs an older clue reads the file itself. */
#define CLUE_PATH "voice/events.txt"
#define CLUE_BODY 2048u
#define CLUE_UPDATE 4096u
#define CLUE_SHOW 4

/* The loop is the only caller, and the card read is larger than the stack a
 * turn already spends on the prompt. */
static char g_body[CLUE_BODY];
static char g_updated[CLUE_UPDATE] KNOT_EXT_RAM_BSS;

/* Which version of the list this is. A system message caches the clue tail, and
 * a card read per round to prove it unchanged is the cost that cache exists to
 * remove; this counter changes when the list does. */
static uint16_t g_generation;

static bool digits(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return false;
    }
    return n > 0;
}

/* `YYYYMMDD` and `HHMMSS` anywhere in the path, which is how the folders are
 * named. A path with neither answers "no clock". */
static void when_of(const char *path, char *out, size_t cap)
{
    const char *date = NULL;
    const char *clock = NULL;

    if (!path)
        path = "";

    for (const char *p = path; *p; ) {
        while (*p == '/')
            p++;

        const char *slash = strchr(p, '/');
        size_t n = slash ? (size_t)(slash - p) : strlen(p);
        const char *dot = memchr(p, '.', n);
        size_t stem = dot ? (size_t)(dot - p) : n;

        if (stem == 8 && digits(p, 8))
            date = p;
        if (stem == 6 && digits(p, 6))
            clock = p;

        if (!slash)
            break;
        p = slash + 1;
    }

    if (!date || !clock || cap < 20) {
        snprintf(out, cap, "no clock");
        return;
    }

    snprintf(out, cap, "%.4s-%.2s-%.2s %.2s:%.2s:%.2s",
             date, date + 4, date + 6, clock, clock + 2, clock + 4);
}

static size_t load(void)
{
    knot_file_t *f = knot_file_open(CLUE_PATH);
    size_t have = 0;

    if (!f)
        return 0;

    long size = knot_file_size(f);

    if (size > 0) {
        long n = size;
        long off = 0;

        if (n > (long)sizeof g_body - 1)
            n = (long)sizeof g_body - 1;
        if (size > n)
            off = size - n;

        long got = knot_file_read(f, off, g_body, (size_t)n);

        if (got > 0) {
            have = (size_t)got;
            g_body[have] = '\0';

            /* A tail that starts mid-line is not a line. */
            if (off > 0) {
                char *nl = strchr(g_body, '\n');

                if (nl) {
                    size_t rest = strlen(nl + 1);

                    memmove(g_body, nl + 1, rest + 1);
                    have = rest;
                } else {
                    have = 0;
                    g_body[0] = '\0';
                }
            }
        }
    }

    knot_file_close(f);
    return have;
}

bool knot_clue_add(const char *kind, const char *path, int lines,
                   const char *extra)
{
    char when[24];
    char line[320];
    int wrote;
    size_t have;
    size_t add;

    if (!kind || !kind[0] || !path || !path[0] || lines < 0)
        return false;

    if (!knot_sd_ready())
        return false;

    (void)knot_file_mkdir("voice");
    when_of(path, when, sizeof when);

    wrote = snprintf(line, sizeof line, "%s %s%s%s, %d %s, %s",
                     kind, when,
                     (extra && extra[0]) ? " " : "",
                     (extra && extra[0]) ? extra : "",
                     lines, lines == 1 ? "line" : "lines", path);

    if (wrote <= 0 || (size_t)wrote >= sizeof line)
        return false;

    have = load();
    add = (size_t)wrote;

    while (have > 0 && have + add + 1u >= sizeof g_body) {
        char *nl = strchr(g_body, '\n');

        if (!nl) {
            have = 0;
            g_body[0] = '\0';
            break;
        }

        size_t rest = strlen(nl + 1);

        memmove(g_body, nl + 1, rest + 1);
        have = rest;
    }

    memcpy(g_body + have, line, add);
    g_body[have + add] = '\n';
    have += add + 1u;

    if (knot_file_write(CLUE_PATH, g_body, have) != (long)have) {
        knot_log(KNOT_LOG_WARN, "clue: the card did not take %s", CLUE_PATH);
        return false;
    }

    g_generation++;
    return true;
}

/* Whether this one line holds the path. `strstr(p, path)` would search the
 * lines after it too, and a retitle would then match the first meeting in the
 * file for a path that only appears further down. */
static bool line_has(const char *p, size_t n, const char *what)
{
    size_t want = strlen(what);

    if (want == 0 || n < want)
        return false;

    for (size_t i = 0; i + want <= n; i++)
        if (memcmp(p + i, what, want) == 0)
            return true;

    return false;
}

bool knot_clue_update(const char *kind, const char *path, int lines,
                      const char *extra)
{
    char when[24];
    char line[320];
    int wrote;

    if (!kind || !kind[0] || !path || !path[0] || lines < 0)
        return false;
    if (!knot_sd_ready())
        return false;

    when_of(path, when, sizeof when);
    wrote = snprintf(line, sizeof line, "%s %s%s%s, %d %s, %s",
                     kind, when,
                     (extra && extra[0]) ? " " : "",
                     (extra && extra[0]) ? extra : "",
                     lines, lines == 1 ? "line" : "lines", path);

    if (wrote <= 0 || (size_t)wrote >= sizeof line)
        return false;

    size_t have = load();
    char *out = g_updated;
    size_t at = 0;
    bool replaced = false;

    /* A temporary larger than the page: the old tail plus one longer line has
     * to fit before the oldest lines are trimmed off the front. Trimming in the
     * 2 KB page while copying is how a retitle used to lose its own line. */
    for (char *p = g_body; have > 0 && *p; ) {
        char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);

        if (!replaced && n > 0 && strncmp(p, kind, strlen(kind)) == 0 &&
            line_has(p, n, path)) {
            if (at + (size_t)wrote + 1u < sizeof g_updated) {
                memcpy(out + at, line, (size_t)wrote);
                at += (size_t)wrote;
                out[at++] = '\n';
                replaced = true;
            }
        } else if (n > 0 && at + n + 1u < sizeof g_updated) {
            memcpy(out + at, p, n);
            at += n;
            out[at++] = '\n';
        }

        if (!nl)
            break;
        p = nl + 1;
    }

    if (!replaced && at + (size_t)wrote + 1u < sizeof g_updated) {
        memcpy(out + at, line, (size_t)wrote);
        at += (size_t)wrote;
        out[at++] = '\n';
    }

    while (at > CLUE_BODY) {
        char *nl = memchr(out, '\n', at);

        if (!nl) {
            at = 0;
            break;
        }

        size_t drop = (size_t)(nl - out) + 1u;

        memmove(out, out + drop, at - drop);
        at -= drop;
    }

    if (knot_file_write(CLUE_PATH, out, at) != (long)at) {
        knot_log(KNOT_LOG_WARN, "clue: the card did not take %s", CLUE_PATH);
        return false;
    }

    g_generation++;
    return true;
}

uint16_t knot_clue_generation(void)
{
    return g_generation;
}

size_t knot_clue_recent(char *out, size_t cap)
{
    size_t have;
    int seen = 0;
    char *start;

    if (!out || cap == 0)
        return 0;

    out[0] = '\0';

    if (!knot_sd_ready())
        return 0;

    have = load();

    if (have == 0)
        return 0;

    while (have > 0 && g_body[have - 1] == '\n')
        g_body[--have] = '\0';

    start = g_body;

    for (char *p = g_body; *p; p++) {
        if (*p == '\n')
            seen++;
    }

    /* `seen` counts the breaks, so the lines are one more. */
    while (seen + 1 > CLUE_SHOW) {
        char *nl = strchr(start, '\n');

        if (!nl)
            break;

        start = nl + 1;
        seen--;
    }

    snprintf(out, cap, "%s", start);
    return strlen(out);
}
