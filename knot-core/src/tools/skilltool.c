#include "tools/skilltool.h"

#include "knot/args.h"
#include "skills/skilldir.h"

#include "knot/settings.h"
#include "knot/skill.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define OUT_MAX   1024u
#define WORD_MAX  16u
/* A body arrives as one argument, and this is the widest this tool takes in one
 * call: past it the refusal says to assemble the body with `append`, which is
 * how a document larger than one call is written at all. */
#define TEXT_MAX  512u

/* One wording for one rule, so every op that names it names it the same way. */
#define NAME_RULE "name must be a-z0-9- with single hyphens, at most 24 B"

/* One answer accumulating in a buffer. A line that does not fit ends the answer,
 * because half a size reads as a different size. */
typedef struct {
    char *text;
    size_t cap;
    size_t n;
} out_t;

static void putf(out_t *o, const char *fmt, ...)
{
    size_t room = o->cap > o->n + 1 ? o->cap - o->n - 1 : 0;
    va_list ap;

    if (room == 0)
        return;

    va_start(ap, fmt);
    int n = vsnprintf(o->text + o->n, room + 1, fmt, ap);
    va_end(ap);

    if (n < 0 || (size_t)n > room) {
        o->n = o->cap - 1;
        o->text[o->n] = '\0';
        return;
    }

    o->n += (size_t)n;
}

/* A refusal states the rule it broke: the next attempt should be a different
 * one, not the same one with a different name. */
static void refuse(out_t *o, const char *why)
{
    putf(o, "refused: %s\n", why);
}

static bool live(const char *name)
{
    for (size_t i = 0; i < knot_skills_count(); i++) {
        if (strcmp(knot_skills_get(i)->name, name) == 0)
            return true;
    }

    return false;
}

static const char *origin_text(uint8_t origin)
{
    return origin == KNOT_ORIGIN_MODEL ? "model"
           : origin == KNOT_ORIGIN_PERSON ? "person" : "unknown";
}

static void list_op(out_t *o)
{
    for (size_t i = 0; i < knot_skills_count(); i++) {
        const knot_skill_t *s = knot_skills_get(i);

        putf(o, "%s: %u B, origin %s: %s\n", s->name, (unsigned)s->body,
             origin_text(s->origin), s->desc);
    }

    if (knot_skills_count() == 0)
        putf(o, "no skills on internal flash\n");

    putf(o, "%u of %u skills\n", (unsigned)knot_skills_count(),
         (unsigned)KNOT_SKILLS_MAX);

    char notes[256];
    size_t n = knot_skills_skip_notes(notes, sizeof notes);

    if (n > 0)
        putf(o, "%s", notes);
}

/* One answer for every mutation: what the roster says now, or why it says
 * nothing. Reading back rather than trusting the write is the whole point of
 * carrying the size in the answer. */
static void written(out_t *o, const char *verb, const char *name)
{
    knot_skills_rescan();

    knot_skill_t sk;
    knot_skill_rc_t rc = knot_skill_read(name, &sk);

    if (rc != KNOT_SKILL_OK) {
        refuse(o, knot_skill_rc_text(rc));
        return;
    }

    if (!live(name)) {
        refuse(o, "the roster is full: remove one first");
        return;
    }

    putf(o, "%s %s: %u B, origin %s\n", verb, sk.name, (unsigned)sk.body,
         origin_text(sk.origin));
}

static void write_op(out_t *o, const char *name, const char *desc,
                     const char *text, size_t len, bool from_model)
{
    if (!knot_skill_name_ok(name)) {
        refuse(o, NAME_RULE);
        return;
    }
    if (desc[0] == '\0') {
        refuse(o, "write needs a description: the line the roster shows");
        return;
    }
    /* A skill whose body never arrived is a frontmatter block and nothing else:
     * the roster lists it and the model that reads it back learns nothing. That
     * happens on a misspelled field, so it is refused rather than written. */
    if (len == 0) {
        refuse(o, "write needs text: the body of the skill");
        return;
    }
    if (!live(name) && knot_skills_count() >= KNOT_SKILLS_MAX) {
        refuse(o, knot_skill_rc_text(KNOT_SKILL_FULL));
        return;
    }

    knot_skill_rc_t rc = knot_skill_write(
        name, desc, text, len,
        from_model ? KNOT_ORIGIN_MODEL : KNOT_ORIGIN_PERSON);

    if (rc != KNOT_SKILL_OK) {
        refuse(o, knot_skill_rc_text(rc));
        return;
    }

    written(o, "wrote", name);
}

static void append_op(out_t *o, const char *name, const char *text, size_t len)
{
    if (!knot_skill_name_ok(name)) {
        refuse(o, NAME_RULE);
        return;
    }
    if (len == 0) {
        refuse(o, "append needs text");
        return;
    }
    if (!live(name)) {
        refuse(o, knot_skill_rc_text(KNOT_SKILL_NOT_FOUND));
        return;
    }

    knot_skill_rc_t rc = knot_skill_append(name, text, len);

    if (rc != KNOT_SKILL_OK) {
        refuse(o, knot_skill_rc_text(rc));
        return;
    }

    written(o, "appended to", name);
}

static void rm_op(out_t *o, const char *name)
{
    if (!knot_skill_name_ok(name)) {
        refuse(o, NAME_RULE);
        return;
    }

    knot_skill_rc_t rc = knot_skill_remove(name);

    if (rc != KNOT_SKILL_OK) {
        refuse(o, knot_skill_rc_text(rc));
        return;
    }

    knot_skills_rescan();
    putf(o, "removed %s\n", name);
}

/* Every path ends here, refusal or answer: the bytes the caller may emit are
 * whatever landed in `o`, and a refusal is an answer the model has to read. */
static knot_tool_rc_t finish(out_t *o, size_t *used)
{
    if (used)
        *used = o->n;
    return KNOT_TOOL_DONE;
}

/* A mutation names a skill, so every one of them starts by reading the field
 * the whole feature is addressed by. ABSENT and too-long are two different
 * things to tell a caller: one is a missing argument, the other a rule. */
static bool name_of(out_t *o, const char *args, size_t len, char *name, size_t cap)
{
    knot_arg_t got = knot_arg_text(args, len, "name", name, cap);

    if (got == KNOT_ARG_LONG)
        refuse(o, NAME_RULE);
    else if (got != KNOT_ARG_OK)
        refuse(o, "name is required");

    return got == KNOT_ARG_OK;
}

/* Static for the reason the station tool's are: the loop's stack is already half
 * spent by the time a tool runs, and a call is single-flight - one `call` row at
 * a time, and a turn owns its calls - so one copy of these outlives its use.
 * Left on the stack they cost 1,300 bytes here plus the writer's buffers below
 * them, and `skill write` over the cable overflowed the 8 KB loop stack. */
static char g_desc[TEXT_MAX];
static char g_text[TEXT_MAX];

/* `from_model` is what the frontmatter records: the loop passes its call, the
 * console passes nothing, and a person writing over the cable is told apart from
 * a turn that decided to write. */
static knot_tool_rc_t knot_skill_run(const char *args, size_t len, bool from_model,
                              char *out, size_t cap, size_t *used)
{
    out_t o = { out, cap, 0 };
    char op[WORD_MAX];
    char name[KNOT_SKILL_NAME_MAX + 1];
    char *desc = g_desc;
    char *text = g_text;
    size_t text_len = 0;

    desc[0] = '\0';
    text[0] = '\0';

    if (cap == 0)
        return KNOT_TOOL_DONE;

    out[0] = '\0';

    if (knot_arg_text(args, len, "op", op, sizeof op) != KNOT_ARG_OK) {
        refuse(&o, "op must be list, write, append or rm");
        return finish(&o, used);
    }

    if (strcmp(op, "list") == 0) {
        list_op(&o);
        return finish(&o, used);
    }

    if (strcmp(op, "write") != 0 && strcmp(op, "append") != 0
        && strcmp(op, "rm") != 0) {
        refuse(&o, "op must be list, write, append or rm");
        return finish(&o, used);
    }

    /* A skill is authored only when the person said so: the setting is the one
     * place that decides it, and a refusal names the key to change. */
    if (!knot_settings_skill_author()) {
        refuse(&o, "skill.author is off: set it to on to author a skill");
        return finish(&o, used);
    }

    if (!name_of(&o, args, len, name, sizeof name))
        return finish(&o, used);

    if (strcmp(op, "rm") == 0) {
        rm_op(&o, name);
        return finish(&o, used);
    }

    knot_arg_t t = knot_arg_text(args, len, "text", text, TEXT_MAX);

    if (t == KNOT_ARG_LONG) {
        refuse(&o, "text is past the per-call cap: write, then append");
        return finish(&o, used);
    }
    if (t == KNOT_ARG_OK)
        text_len = strlen(text);

    if (strcmp(op, "append") == 0) {
        append_op(&o, name, text, text_len);
        return finish(&o, used);
    }

    knot_arg_t described = knot_arg_text(args, len, "description", desc,
                                         TEXT_MAX);

    if (described == KNOT_ARG_LONG) {
        refuse(&o, "description is past the per-call cap: the roster line is 96 B");
        return finish(&o, used);
    }
    if (described != KNOT_ARG_OK)
        desc[0] = '\0';

    write_op(&o, name, desc, text, text_len, from_model);
    return finish(&o, used);
}

knot_tool_rc_t knot_skill_start(const knot_args_t *args, void *ctx)
{
    static char out[OUT_MAX];
    size_t n = 0;

    knot_skill_run(args->json, args->len, ctx != NULL, out, sizeof out, &n);
    knot_tool_emit(out, n);
    return KNOT_TOOL_DONE;
}
