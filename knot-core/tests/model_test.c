/* L0: the body of a request that carries words of its own.
 *
 * A transform is the same transport as a turn with the identity left out:
 * no skills, no journal, no memory, no tool table, and a message list the
 * caller built. Those absences are the feature - a fold of minutes or a
 * translation is worse and dearer when the board's own history rides along -
 * so they are what these probes hold: the fragment arrives verbatim, nothing
 * else does, and the body is one whole object a provider can read.
 *
 * The second half is where the answer lands. A caller's buffer, never the
 * turn's: a translation that overwrote an answer the cable is still reading
 * would be a defect no log would name. */

#include "knot_internal.h"

#include "json/json.h"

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

#define MESSAGES \
    "[{\"role\":\"system\",\"content\":\"translate\"}," \
    "{\"role\":\"user\",\"content\":\"the room agreed\"}]"

/* The whole body, assembled the way the transport assembles it: the source is
 * a callback that is asked for bytes until it has none. */
static size_t body_of(char *out, size_t cap)
{
    size_t n = 0;

    for (;;) {
        size_t moved = knot_model_source(NULL, out + n, cap - n);

        if (moved == 0)
            return n;

        n += moved;
    }
}

static void a_prompt_is_a_body_and_nothing_else(void)
{
    char answer[128] = "";
    char body[1024];

    probe("a message array is accepted",
          knot_model_begin_prompt(MESSAGES, strlen(MESSAGES), answer,
                                  sizeof answer));

    knot_core.cfg.model = "m-test";

    size_t n = body_of(body, sizeof body - 1u);

    body[n] = '\0';

    probe("the body names the model", strncmp(body, "{\"model\":\"m-test", 16) == 0);
    probe("the body asks for a stream", strstr(body, "\"stream\":true") != NULL);
    probe("the caller's messages arrive verbatim", strstr(body, &MESSAGES[1]) != NULL);

    /* No table, because nothing may be called: a transform that could reach a
     * tool would be a turn wearing another name. */
    probe("no tool table is carried", strstr(body, "\"tools\"") == NULL);
    probe("no tool is named", strstr(body, "\"tool_calls\"") == NULL);

    /* And no identity: the assembled prompt is what carries skills, memory and
     * the person, so its absence is this request's whole point. The list must
     * begin with the caller's first message, byte for byte. */
    const char *list = strstr(body, "\"messages\":[");
    const size_t inner = strlen(MESSAGES) - 2u;

    probe("the message list begins with the caller's own",
          list && strncmp(list + 12, &MESSAGES[1], inner) == 0);

    /* Two roles, both the caller's. A third would be the board's. */
    unsigned roles = 0;

    for (const char *at = body; (at = strstr(at, "\"role\"")) != NULL; at += 6)
        roles++;

    probe("the body holds only the caller's roles", roles == 2);

    probe("the body is one whole object", knot_json_object_whole(body, n));
    probe("the body closes once", body[n - 1] == '}');
}

static void a_fragment_that_is_not_whole_is_refused(void)
{
    char answer[128];

    /* A prefix that happens to parse is the failure this guards: a provider
     * answers what it was given, and half a message list is a different
     * question. */
    probe("an object is not a message list",
          !knot_model_begin_prompt("{\"a\":1}", 7, answer, sizeof answer));
    probe("an unclosed array is refused",
          !knot_model_begin_prompt("[{\"a\":1}", 8, answer, sizeof answer));
    probe("trailing text is refused",
          !knot_model_begin_prompt("[] x", 4, answer, sizeof answer));
    probe("nothing is refused",
          !knot_model_begin_prompt(NULL, 0, answer, sizeof answer));
    probe("no answer buffer is refused",
          !knot_model_begin_prompt("[]", 2, NULL, 0));
    probe("an empty array is a list of no messages",
          knot_model_begin_prompt("[]", 2, answer, sizeof answer));
}

static void the_answer_lands_in_the_callers_buffer(void)
{
    char answer[64];
    const char *line = "data: {\"choices\":[{\"delta\":{\"content\":\"hi\"}}]}\n";

    strcpy(knot_core.answer, "abc");
    knot_core.answer_len = 3;

    probe("the request begins",
          knot_model_begin_prompt(MESSAGES, strlen(MESSAGES), answer,
                                  sizeof answer));

    knot_model_sse_feed(line, strlen(line));

    probe("the caller's buffer has the words", strcmp(answer, "hi") == 0);
    probe("the turn's answer is untouched", knot_core.answer_len == 3);
    probe("the turn's answer is untouched, byte for byte",
          strcmp(knot_core.answer, "abc") == 0);

    /* The answer is bounded by the caller's buffer, cut on a character edge. */
    char small[3];
    const char *longer =
        "data: {\"choices\":[{\"delta\":{\"content\":\"abcdef\"}}]}\n";

    probe("a small buffer still begins",
          knot_model_begin_prompt("[]", 2, small, sizeof small));

    knot_model_sse_feed(longer, strlen(longer));

    probe("the answer is cut to the buffer", strcmp(small, "ab") == 0);

    /* And the next turn's request is the turn's again: the mode is not sticky. */
    char spare[32];

    strcpy(spare, "untouched");

    knot_model_begin(false);
    knot_core.cfg.model = "m-test";
    knot_core.answer_len = 0;
    knot_core.answer[0] = '\0';

    const char *again = "data: {\"choices\":[{\"delta\":{\"content\":\"yo\"}}]}\n";

    knot_model_sse_feed(again, strlen(again));

    probe("an ordinary request answers the turn",
          strcmp(knot_core.answer, "yo") == 0);
    probe("and leaves the caller's buffer alone", strcmp(spare, "untouched") == 0);
}

/* The envelope the loop charges is the body minus the messages, measured
 * against the body the transport actually assembles: a literal edited in
 * `model.c` without the charge drifting is caught here. */
static void the_envelope_matches_the_body(void)
{
    char answer[16];
    char body[1024];

    knot_core.cfg.model = "m-test";

    probe("a prompt request begins",
          knot_model_begin_prompt(MESSAGES, strlen(MESSAGES), answer,
                                  sizeof answer));

    size_t n = body_of(body, sizeof body - 1u);

    /* The caller's list, minus the two brackets the body's own frame carries. */
    size_t messages = strlen(MESSAGES) - 2u;
    size_t frame = knot_model_envelope_len(false);

    probe("the plain envelope is the body minus the messages",
          frame == n - messages);
}

int main(void)
{
    a_prompt_is_a_body_and_nothing_else();
    a_fragment_that_is_not_whole_is_refused();
    the_answer_lands_in_the_callers_buffer();
    the_envelope_matches_the_body();

    if (g_failures) {
        fprintf(stderr, "model: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("model: %u checks passed\n", g_checks);
    return 0;
}
