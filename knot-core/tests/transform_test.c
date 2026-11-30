/* L0: a request with no identity, end to end over the fake transport.
 *
 * Two things are asserted. The first is what goes on the wire: the caller's
 * message list and nothing else - no tool table, no skills, no journal - which
 * is the whole point of the request and the one thing a unit test of the body
 * alone cannot see, because the body is assembled by the same callback that
 * feeds the transport.
 *
 * The second is the shape of the wait: one at a time, a verdict that is taken
 * once, and a refusal that names its reason instead of queueing behind a turn
 * the board is having. */

#include "knot/transform.h"

#include "knot/config.h"
#include "knot/log.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot_internal.h"

#include "json/json.h"

#include "host.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned g_checks;
static unsigned g_failures;
static char g_root[256];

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

static bool boot(void)
{
    snprintf(g_root, sizeof g_root, "/tmp/knot-transform-XXXXXX");

    if (!mkdtemp(g_root)) {
        fprintf(stderr, "transform: temp dir failed\n");
        return false;
    }

    knot_host_set_root(g_root);

    knot_store_t *flash = knot_store_open();

    if (!flash || knot_log_init(flash) != 0)
        return false;
    if (knot_settings_open(knot_host_kv()) != 0)
        return false;

    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;

    knot_core.cfg.url = "http://127.0.0.1/llm";
    knot_core.cfg.auth = "";
    knot_core.cfg.model = "m-test";
    return true;
}

/* One stream, in two pieces and an end marker. The fake splits responses on a
 * line of three dashes, so a suite that asks twice is answered twice. */
static bool write_fixture(void)
{
    char path[320];

    snprintf(path, sizeof path, "%s/fixture.txt", g_root);

    FILE *f = fopen(path, "wb");

    if (!f)
        return false;

    fputs("data: {\"choices\":[{\"delta\":{\"content\":\"hel\"}}]}\n\n", f);
    fputs("data: {\"choices\":[{\"delta\":{\"content\":\"lo\"}}]}\n\n", f);
    fputs("data: [DONE]\n\n", f);
    fputs("---\n", f);
    fputs("data: {\"choices\":[{\"delta\":{\"content\":\"again\"}}]}\n\n", f);
    fputs("data: [DONE]\n\n", f);
    fclose(f);

    return setenv("KNOT_FIXTURE", path, 1) == 0;
}

static void pump(void)
{
    for (unsigned i = 0; i < 2000u && knot_transform_busy(); i++)
        knot_transform_poll();
}

static void one_answer_one_taker(void)
{
    char out[128];
    size_t used = 0;

    probe("the request starts", knot_transform_ask(MESSAGES, strlen(MESSAGES)));
    probe("it is in flight", knot_transform_busy());

    /* The wire is one request: a second ask is refused with the reason, not
     * queued behind the first. */
    probe("a second ask while one runs is refused",
          !knot_transform_ask(MESSAGES, strlen(MESSAGES)));
    probe("and the refusal names the one in flight",
          strstr(knot_transform_note(), "in flight") != NULL);

    pump();

    probe("it ends", !knot_transform_busy());

    memset(out, 0, sizeof out);
    probe("the verdict is the words", knot_transform_take(out, sizeof out, &used) == 1);
    probe("the words are the stream's", strcmp(out, "hello") == 0);
    probe("the length is the words'", used == 5);

    /* Taken once. A second take is not the same answer again. */
    probe("a second take has nothing",
          knot_transform_take(out, sizeof out, &used) == 0);
    probe("and reports no bytes", used == 0);
}

static void what_went_on_the_wire(void)
{
    size_t blen = 0;
    const char *body = knot_host_net_body(&blen);

    probe("a body went out", blen > 0 && body != NULL);
    probe("the caller's messages are on it",
          body && strstr(body, MESSAGES) != NULL);

    /* The absences are the feature. A transform that carried the tool table
     * would be a turn wearing another name, and one that carried the journal
     * would be paying for prompt bytes with the words it was asked to fold. */
    probe("no tool table rode along", body && strstr(body, "\"tools\"") == NULL);
    probe("no tool call rode along", body && strstr(body, "\"tool_calls\"") == NULL);
    probe("the body is one whole object",
          body && knot_json_object_whole(body, blen));
}

static void a_fragment_that_is_not_a_list_is_refused(void)
{
    char big[KNOT_TRANSFORM_REQ_MAX + 64u];

    probe("an object is not a message list",
          !knot_transform_ask("{\"a\":1}", 7));
    probe("the refusal names the array",
          strstr(knot_transform_note(), "array") != NULL);

    /* A list longer than the request a board can hold space for. */
    size_t at = 0;

    big[at++] = '[';
    big[at++] = '"';

    for (unsigned i = 0; i < KNOT_TRANSFORM_REQ_MAX + 8u; i++)
        big[at++] = 'a';

    big[at++] = '"';
    big[at++] = ']';

    probe("a list past the request bound is refused",
          !knot_transform_ask(big, at));
    probe("the refusal names the bound",
          strstr(knot_transform_note(), "over") != NULL);
}

static void the_next_request_is_the_next_question(void)
{
    char out[128];
    size_t used = 0;

    probe("a second request starts",
          knot_transform_ask(MESSAGES, strlen(MESSAGES)));
    pump();

    memset(out, 0, sizeof out);
    probe("and its answer is its own",
          knot_transform_take(out, sizeof out, &used) == 1 &&
          strcmp(out, "again") == 0);
}

int main(void)
{
    if (!boot() || !write_fixture()) {
        fprintf(stderr, "transform: boot failed\n");
        return 1;
    }

    one_answer_one_taker();
    what_went_on_the_wire();
    a_fragment_that_is_not_a_list_is_refused();
    the_next_request_is_the_next_question();

    if (g_failures) {
        fprintf(stderr, "transform: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("transform: %u checks passed\n", g_checks);
    return 0;
}
