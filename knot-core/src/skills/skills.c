#include "knot_internal.h"
#include "knot/seeds.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The roster is a bounded set of entries and nothing else: the body a turn
 * needs is read from the volume when it asks, because a tool exchange does not
 * survive the turn that produced it. What is kept here is the half a prompt
 * pays for every time. */

static knot_skill_t g_skills[KNOT_SKILLS_MAX];
static size_t g_count;

/* Names the walk refused. The reason is kept rather than the severity, because
 * the reason is what a model needs to repair its own write. */
typedef struct {
    char name[KNOT_SKILL_NAME_MAX + 1];
    uint8_t rc;
} skip_t;

static skip_t g_skip[KNOT_SKILL_SKIP_MAX];
static size_t g_skip_n;
static uint8_t g_dropped;      /* refused past the notes, or past the cap */

const char *knot_skill_rc_text(knot_skill_rc_t rc)
{
    switch (rc) {
    case KNOT_SKILL_OK:             return "live";
    case KNOT_SKILL_NO_FILE:        return "no SKILL.md";
    case KNOT_SKILL_NO_DESC:        return "description missing";
    case KNOT_SKILL_BAD_NAME:       return "name is not a-z0-9-";
    case KNOT_SKILL_TOO_LARGE:      return "SKILL.md past 4096 B";
    case KNOT_SKILL_DIR_TOO_LARGE:  return "directory past 16384 B";
    case KNOT_SKILL_FULL:           return "the skill roster is full";
    case KNOT_SKILL_IO:             return "the volume refused";
    case KNOT_SKILL_NOT_FOUND:      return "no such skill";
    }
    return "unknown";
}

void knot_skills_reset(void)
{
    memset(g_skills, 0, sizeof g_skills);
    memset(g_skip, 0, sizeof g_skip);
    g_count = 0;
    g_skip_n = 0;
    g_dropped = 0;
}

/* Sorted on the way in: a directory walk returns whatever the medium's order
 * happens to be, and a roster that reorders itself between two boots is one a
 * test cannot assert and a person cannot compare. */
bool knot_skills_insert(const knot_skill_t *sk)
{
    if (g_count >= KNOT_SKILLS_MAX)
        return false;

    size_t at = g_count;

    while (at > 0 && strcmp(g_skills[at - 1].name, sk->name) > 0) {
        g_skills[at] = g_skills[at - 1];
        at--;
    }

    g_skills[at] = *sk;
    g_count++;
    return true;
}

void knot_skills_skip(const char *name, knot_skill_rc_t rc)
{
    if (g_skip_n >= KNOT_SKILL_SKIP_MAX) {
        g_dropped++;
        return;
    }

    snprintf(g_skip[g_skip_n].name, sizeof g_skip[g_skip_n].name, "%s", name);
    g_skip[g_skip_n].rc = (uint8_t)rc;
    g_skip_n++;
}

size_t knot_skills_count(void)
{
    return g_count;
}

const knot_skill_t *knot_skills_get(size_t i)
{
    return i < g_count ? &g_skills[i] : NULL;
}

/* One answer accumulating in a buffer. A line that does not fit ends the roster
 * at the line before it: half a path is a path to somewhere else, and half a
 * reason reads as a different rule. */
typedef struct {
    char *text;
    size_t cap;
    size_t n;
    bool full;
} out_t;

static void put_len(out_t *o, const char *s, size_t len)
{
    if (o->n + len + 1 >= o->cap) {
        o->full = true;
        return;
    }

    memcpy(o->text + o->n, s, len);
    o->n += len;
    o->text[o->n] = '\0';
}

static void putf(out_t *o, const char *fmt, ...)
{
    size_t room = o->cap > o->n + 1 ? o->cap - o->n - 1 : 0;
    va_list ap;

    if (room == 0) {
        o->full = true;
        return;
    }

    va_start(ap, fmt);
    int n = vsnprintf(o->text + o->n, room + 1, fmt, ap);
    va_end(ap);

    /* A formatter that did not fit has already written its first `room` bytes.
     * The terminator goes back to where the line started so they never leave:
     * the answer stays a whole number of lines. */
    if (n < 0 || (size_t)n > room) {
        o->text[o->n] = '\0';
        o->full = true;
        return;
    }

    o->n += (size_t)n;
}

size_t knot_skills_render(char *out, size_t cap)
{
    out_t o = { out, cap, 0, false };
    const char *header = knot_embed_skills_header();
    size_t header_len = knot_embed_skills_header_len();

    if (cap == 0)
        return 0;

    out[0] = '\0';
    if (header_len > 0)
        put_len(&o, header, header_len);

    /* An empty roster is said out loud rather than left as a blank section: the
     * prompt points at this file for the skills it has, and a pointer to nothing
     * is where a model starts naming the skills it would have written. */
    if (g_count == 0 && g_skip_n == 0)
        putf(&o, "- none live: skills/ holds no SKILL.md\n");

    for (size_t i = 0; i < g_count && !o.full; i++) {
        const knot_skill_t *s = &g_skills[i];

        putf(&o, "- %s: %s (skills/%s/SKILL.md)\n", s->name, s->desc, s->name);
    }

    for (size_t i = 0; i < g_skip_n && !o.full; i++) {
        putf(&o, "- skipped: %s (%s)\n", g_skip[i].name,
             knot_skill_rc_text((knot_skill_rc_t)g_skip[i].rc));
    }

    if (g_dropped > 0 && !o.full)
        putf(&o, "- %u more not listed\n", (unsigned)g_dropped);

    return o.n;
}

size_t knot_skills_skip_notes(char *out, size_t cap)
{
    out_t o = { out, cap, 0, false };

    if (cap == 0 || g_skip_n == 0)
        return 0;

    out[0] = '\0';

    for (size_t i = 0; i < g_skip_n && !o.full; i++) {
        putf(&o, "skipped %s: %s\n", g_skip[i].name,
             knot_skill_rc_text((knot_skill_rc_t)g_skip[i].rc));
    }

    if (g_dropped > 0 && !o.full)
        putf(&o, "%u more not listed\n", (unsigned)g_dropped);

    return o.n;
}

/* The roster as `prompt/skills.md`, derived from the skills on flash when
 * they change. A prompt pays the rendered lines and nothing else, and the file is
 * streamed like any other part of the message. */
bool knot_ctx_skills(void)
{
    return knot_ctx_file("prompt/skills.md");
}
