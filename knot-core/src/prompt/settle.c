#include "knot_internal.h"

#include "knot/prompt.h"
#include "knot/seeds.h"
#include "knot/skill.h"

#include "knot/log.h"

#include <stdio.h>
#include <string.h>

/* The six parts of the system message, as files on internal flash.
 *
 * Three are the person's and three are this firmware's, and the difference is the
 * whole of the rule below:
 *
 *   prompt/SOUL.md      the person's   never overwritten; seeded once when absent
 *   prompt/AGENTS.md    the person's   likewise
 *   prompt/USER.md      the person's   likewise, and an empty page is allowed
 *   prompt/env.md       firmware's     the board's own description
 *   prompt/skills.md    derived        one line per skill on flash
 *   prompt/tools.md     derived        markdown header + JSON tool table
 *
 * A derived file is written only when what it should say differs from what it
 * says. That is what makes "settled" the right word: a boot that finds the files
 * already correct writes nothing at all, and no version number has to be kept in
 * step with the firmware that renders them.
 *
 * The write is whole, and the filesystem is what makes it whole: a power cut
 * during one leaves the old file, never half of the new one.
 */

/* Both derived files are two runs of bytes already in memory - the header this
 * build ships and the roster or table it introduces - so the settle step never
 * holds a file: it compares the volume a window at a time and writes it as a
 * stream. The buffer this used to cost was the widest table the board can offer,
 * 6,400 B of a DRAM that has 6,684 B to spare.
 *
 * A key is the longest line a terminal draws; a window is one line, which is
 * also the largest read a FAT drive answers in one call. */
#define SETTLE_WINDOW 128u

typedef struct {
    const char *head;
    size_t head_len;
    const char *body;
    size_t body_len;
    size_t at;          /* cursor across head, then body */
} settle_t;

static size_t settle_bytes(const settle_t *s)
{
    return s->head_len + s->body_len;
}

/* The next bytes of the file this build would write. `at` is the whole state, so
 * a comparison and a write walk the same source instead of two copies of it. */
static size_t settle_take(void *user, char *out, size_t cap)
{
    settle_t *s = user;
    size_t take = settle_bytes(s) - s->at;

    if (take > cap)
        take = cap;
    if (take == 0)
        return 0;

    /* The head's remaining bytes, then the body's. Each copy runs only while
     * its source still owes bytes, so a NULL head or body - which only ever
     * names a zero-length run - never reaches memcpy. `body_len` is the
     * authority on whether a body exists: it is zero exactly when `body` is
     * NULL, and a caller that breaks that pair faults here, not silently. */
    size_t head_left = s->at < s->head_len ? s->head_len - s->at : 0;
    size_t from_head = take < head_left ? take : head_left;

    if (from_head)
        memcpy(out, s->head + s->at, from_head);

    size_t from_body = take - from_head;

    if (s->body_len && from_body)
        memcpy(out + from_head, s->body + (s->at - s->head_len), from_body);

    s->at += take;
    return take;
}

static bool same_as_volume(const char *name, settle_t *s)
{
    static char held[SETTLE_WINDOW];
    static char want[SETTLE_WINDOW];

    knot_file_t *f = knot_file_open(name);

    if (!f)
        return false;

    long size = knot_file_size(f);
    bool same = size >= 0 && (size_t)size == settle_bytes(s);

    s->at = 0;

    for (long off = 0; same && off < size; off += SETTLE_WINDOW) {
        long got = knot_file_read(f, off, held, sizeof held);

        if (got <= 0 || settle_take(s, want, (size_t)got) != (size_t)got ||
            memcmp(held, want, (size_t)got) != 0)
            same = false;
    }

    knot_file_close(f);
    s->at = 0;
    return same;
}

static bool put_if_changed(const char *name, settle_t *s)
{
    if (same_as_volume(name, s))
        return true;

    s->at = 0;
    return knot_file_write_stream(name, settle_take, s) == (long)settle_bytes(s);
}

/* The roster is the one derived part with a length of its own: it is rendered
 * here because the scan that fills it is the caller's to trigger. */
static char g_roster[KNOT_SKILLS_PROMPT_MAX];

static bool settle_skills(void)
{
    settle_t s = { g_roster, knot_skills_render(g_roster, sizeof g_roster),
                   NULL, 0, 0 };

    return put_if_changed("prompt/skills.md", &s);
}

static bool settle_tools(void)
{
    uint16_t jlen = 0;
    const char *json = knot_model_tools_full(&jlen);
    settle_t s = {
        knot_embed_tools_header(), knot_embed_tools_header_len(),
        json, json ? (size_t)jlen : 0, 0,
    };

    /* What lands here is the same array the next request validates where it lies,
     * so a second check of a copy would only prove the copy was made. */
    return put_if_changed(KNOT_PROMPT_TOOLS_PATH, &s);
}

void knot_parts_settle(void)
{
    if (!put_if_changed("prompt/env.md",
                        &(settle_t){ knot_env_text(), knot_env_len(), NULL, 0, 0 }))
        knot_log(KNOT_LOG_ERROR, "prompt: env.md could not be written");

    if (!settle_skills())
        knot_log(KNOT_LOG_ERROR, "prompt: skills.md could not be written");

    if (!settle_tools())
        knot_log(KNOT_LOG_ERROR, "prompt: tools.md could not be written");

    /* A cached system message is these files' words; the version says whether
     * the reader may still stand behind them. */
    knot_prompt_changed();
}
