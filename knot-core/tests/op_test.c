/* L0: a tool's verbs, its schema, and the sentence a wrong guess is given.
 *
 * A tool used to keep three lists of its verbs: the enum in its schema, the
 * chain of `strcmp` that dispatched, and the string a refusal printed. They
 * drifted. `voice` shipped with eight verbs in the enum and thirteen in the
 * chain, so `say` and `asr` were reachable, undocumentable, and never called -
 * a capability the board had and the model could not see.
 *
 * These probes hold the two lists that remain to each other: every row a schema
 * offers has a row in the table, every row marked `model` appears in the schema,
 * and every parameter a model-facing verb needs is described somewhere in the
 * same object. The third list is gone, which is what this file exists to keep. */

#include "canvas/screentool.h"
#include "tools/voicetool.h"
#include "tools/remindtool.h"

#include "knot/args.h"
#include "knot/op.h"
#include "knot/tool.h"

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

/* ---- a table of this file's own, so a run costs no device ---- */

static knot_tool_rc_t op_a(char *out, size_t cap, size_t *used, const char *args,
                           size_t len)
{
    (void)args;
    (void)len;
    return knot_reply(out, cap, used, KNOT_TOOL_DONE, "a ran\n");
}

static knot_tool_rc_t op_b(char *out, size_t cap, size_t *used, const char *args,
                           size_t len)
{
    (void)args;
    (void)len;
    return knot_reply(out, cap, used, KNOT_TOOL_DONE, "b ran\n");
}

static const knot_op_t TWO[] = {
    { "alpha", op_a, true },
    { "beta",  op_b, false },
    { NULL,    NULL, false }
};

/* One dispatch, with the answer and the code it produced. */
typedef struct {
    char   out[256];
    size_t used;
    knot_tool_rc_t rc;
} answer_t;

static answer_t dispatch(const knot_op_t *ops, const char *args)
{
    answer_t a;

    memset(&a, 0, sizeof a);
    a.rc = knot_op_dispatch(ops, args, strlen(args), a.out, sizeof a.out, &a.used);
    return a;
}

static void the_names_are_one_sentence(void)
{
    char out[64];

    probe("names: two rows read as 'a or b'",
          knot_op_names(TWO, out, sizeof out) > 0 && strcmp(out, "alpha or beta") == 0);

    probe("names: a single row is its name",
          knot_op_names(&TWO[1], out, sizeof out) > 0 && strcmp(out, "beta") == 0);

    probe("names: an empty table is empty",
          knot_op_names(&TWO[2], out, sizeof out) == 0 && out[0] == '\0');

    probe("names: a zero buffer answers zero", knot_op_names(TWO, out, 0) == 0);

    /* `alpha or beta` needs ten bytes with the terminator; nine has no room for
     * a whole second name, so the sentence stops before it rather than inside
     * it. A cut name is a name the board does not have. */
    probe("names: truncation keeps whole names",
          knot_op_names(TWO, out, 10) > 0 && strcmp(out, "alpha") == 0);

    probe("names: truncation past one name keeps the second",
          knot_op_names(TWO, out, 16) > 0 && strcmp(out, "alpha or beta") == 0);

    /* The longest table is held to the buffer its own refusal uses. */
    {
        const knot_op_t *ops = knot_voicetool_ops(NULL);
        char all[192];

        probe("names: the voice table fits one sentence",
              knot_op_names(ops, all, sizeof all) > 0 && strlen(all) + 1 <= sizeof all);
    }

    {
        const knot_op_t *ops = knot_screentool_ops(NULL);
        char all[192];

        probe("names: the screen table fits one sentence",
              knot_op_names(ops, all, sizeof all) > 0 && strlen(all) + 1 <= sizeof all);
    }
}

static void a_wrong_guess_is_told_what_to_say(void)
{
    answer_t none = dispatch(TWO, "{}");
    answer_t longop = dispatch(TWO, "{\"op\":\"a-name-too-long\"}");
    answer_t wrong = dispatch(TWO, "{\"op\":\"gamma\"}");

    probe("refusal: no op is a failure", none.rc == KNOT_TOOL_FAILED);
    probe("refusal: no op says 'no op: say'",
          strncmp(none.out, "no op: say ", 11) == 0);
    probe("refusal: no op names the table",
          strstr(none.out, "alpha") && strstr(none.out, "beta"));

    probe("refusal: an op longer than any name is a failure",
          longop.rc == KNOT_TOOL_FAILED);
    probe("refusal: an op longer than any name is not repeated",
          strstr(longop.out, "no op is called that") && !strstr(longop.out, "a-name"));

    probe("refusal: an unknown op is a failure", wrong.rc == KNOT_TOOL_FAILED);
    probe("refusal: an unknown op is quoted back",
          strstr(wrong.out, "no op 'gamma'"));
    probe("refusal: an unknown op names the table", strstr(wrong.out, "alpha"));

    /* The words the actor's own probes look for on the wire. */
    probe("refusal: the link's two spellings are kept",
          strstr(none.out, "no op: say") && strstr(wrong.out, "no op '"));
}

static void a_known_op_runs(void)
{
    answer_t a = dispatch(TWO, "{\"op\":\"alpha\"}");
    answer_t b = dispatch(TWO, "{\"op\":\"beta\"}");

    probe("dispatch: a row marked for a model runs", a.rc == KNOT_TOOL_DONE);
    probe("dispatch: a row kept for the console runs too", b.rc == KNOT_TOOL_DONE);
    probe("dispatch: the row's own words are the answer",
          strstr(a.out, "a ran") && strstr(b.out, "b ran"));

    probe("find: a row is found", knot_op_find(TWO, "beta") == &TWO[1]);
    probe("find: a name that is not there is NULL", knot_op_find(TWO, "gamma") == NULL);
    probe("find: no name is NULL", knot_op_find(TWO, NULL) == NULL);

    /* `model` is a promise about the schema, not about dispatch: the console's
     * `meter` is dispatched and the model never offered it. */
    probe("the table says which rows a model is offered",
          TWO[0].model && !TWO[1].model);
}

/* ---- every name between `"enum":[` and `]` ---- */

static void enum_names_are_rows(const char *schema, const knot_op_t *ops,
                                const char *who)
{
    const char *at = strstr(schema, "\"enum\":[");

    if (!at) {
        probe(who, false);
        return;
    }

    at += sizeof "\"enum\":[" - 1;

    for (;;) {
        char name[24];
        size_t n = 0;

        while (*at == ' ' || *at == ',' || *at == '"')
            at++;

        if (*at == ']' || *at == '\0')
            break;

        while (*at && *at != '"' && n + 1 < sizeof name)
            name[n++] = *at++;

        name[n] = '\0';

        if (*at == '"')
            at++;

        if (n == 0)
            break;

        probe(who, knot_op_find(ops, name) != NULL);
    }
}

static void model_rows_are_in_the_schema(const char *schema, const knot_op_t *ops,
                                         const char *who)
{
    for (; ops->name; ops++) {
        char quoted[48];

        if (!ops->model)
            continue;

        snprintf(quoted, sizeof quoted, "\"%s\"", ops->name);
        probe(who, strstr(schema, quoted) != NULL);
    }
}

static void the_schema_and_the_table_agree(void)
{
    size_t n = 0;
    const knot_op_t *voice = knot_voicetool_ops(&n);

    probe("voice: the table is not empty", voice != NULL && n >= 10);

    model_rows_are_in_the_schema(KNOT_VOICE_TOOL_SCHEMA, voice,
                                 "voice: every model row is in the enum");
    enum_names_are_rows(KNOT_VOICE_TOOL_SCHEMA, voice,
                        "voice: every name in the enum is a row");

    /* `say` is only callable if the model is told where the words go. */
    probe("voice: say's words are described",
          strstr(KNOT_VOICE_TOOL_SCHEMA, "\"text\"") != NULL);

    /* The instruments stay out of the prompt, which is the whole reason they are
     * rows marked false rather than rows that were never written. */
    probe("voice: on is not a verb",
          strstr(KNOT_VOICE_TOOL_SCHEMA, "\"on\"") == NULL &&
          strstr(KNOT_VOICE_TOOL_SUMMARY, " on,") == NULL);
    probe("voice: off is not a verb",
          strstr(KNOT_VOICE_TOOL_SCHEMA, "\"off\"") == NULL);
    probe("voice: meter is not offered to a model",
          strstr(KNOT_VOICE_TOOL_SCHEMA, "\"meter\"") == NULL);
    probe("voice: stream is not offered to a model",
          strstr(KNOT_VOICE_TOOL_SCHEMA, "\"stream\"") == NULL);
    probe("voice: wavinfo is not offered to a model",
          strstr(KNOT_VOICE_TOOL_SCHEMA, "\"wavinfo\"") == NULL);

    /* say names the speaker. The commit path already skips the written answer
     * when these words were queued, so the summary does not have to say so. */
    probe("voice: the summary says say puts text on the speaker",
          strstr(KNOT_VOICE_TOOL_SUMMARY, "puts text on the speaker") != NULL);

    const knot_op_t *screen = knot_screentool_ops(&n);

    probe("screen: the table is not empty", screen != NULL && n == 3);
    model_rows_are_in_the_schema(KNOT_SCREEN_TOOL_SCHEMA, screen,
                                 "screen: every model row is in the enum");
    enum_names_are_rows(KNOT_SCREEN_TOOL_SCHEMA, screen,
                        "screen: every name in the enum is a row");

    const knot_op_t *remind = knot_remind_ops(&n);

    probe("remind: the table is not empty", remind != NULL && n == 3);
    model_rows_are_in_the_schema(KNOT_REMIND_TOOL_SCHEMA, remind,
                                 "remind: every model row is in the enum");
    enum_names_are_rows(KNOT_REMIND_TOOL_SCHEMA, remind,
                        "remind: every name in the enum is a row");

    /* The three hour fields name the reminder, and exactly one is required. */
    probe("remind: when, at and daily are all described",
          strstr(KNOT_REMIND_TOOL_SCHEMA, "\"when\"") != NULL &&
          strstr(KNOT_REMIND_TOOL_SCHEMA, "\"at\"") != NULL &&
          strstr(KNOT_REMIND_TOOL_SCHEMA, "\"daily\"") != NULL);
    probe("remind: the id a cancel names is described",
          strstr(KNOT_REMIND_TOOL_SCHEMA, "\"id\"") != NULL);
}

int main(void)
{
    the_names_are_one_sentence();
    a_wrong_guess_is_told_what_to_say();
    a_known_op_runs();
    the_schema_and_the_table_agree();

    if (g_failures) {
        fprintf(stderr, "op: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("op: %u checks passed\n", g_checks);
    return 0;
}
