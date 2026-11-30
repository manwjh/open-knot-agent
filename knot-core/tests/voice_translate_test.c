/* L0: the first caller of a request with no identity.
 *
 * `transform` was a capability nobody used. This is the use: a turn that is
 * told "say this in English" asks a model that has never met the board - no
 * skills, no journal, no tools - and speaks the answer through the slot the
 * answer uses, so the turn does not then say it twice.
 *
 * What the probe watches is the seam: the request that left (the caller's own
 * sentence and nothing else), the words that came back, and the queue they went
 * into. */

#include "knot/audio.h"
#include "knot/config.h"
#include "knot/log.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/tool.h"
#include "knot_internal.h"
#include "tools/voicetool.h"
#include "voice/voice.h"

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

static bool boot(void)
{
    snprintf(g_root, sizeof g_root, "/tmp/knot-tr-XXXXXX");

    if (!mkdtemp(g_root)) {
        fprintf(stderr, "translate: temp dir failed\n");
        return false;
    }

    knot_host_set_root(g_root);
    knot_host_speaker_attach(true);

    knot_store_t *flash = knot_store_open();

    if (!flash || knot_log_init(flash) != 0)
        return false;
    if (knot_settings_open(knot_host_kv()) != 0)
        return false;

    knot_rec_set_root(g_root);
    knot_play_set_root(g_root);
    knot_caps_note(KNOT_CAP_SPEAKER);
    (void)knot_play_prepare();

    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;

    knot_core.cfg.url = "http://127.0.0.1/llm";
    knot_core.cfg.auth = "";
    knot_core.cfg.model = "m-test";

    if (knot_settings_set("voice.speak", "on") != KNOT_SET_OK)
        return false;
    if (knot_settings_set("tools.base", "http://127.0.0.1") != KNOT_SET_OK)
        return false;

    return true;
}

static bool write_fixture(void)
{
    char path[320];

    snprintf(path, sizeof path, "%s/fixture.txt", g_root);

    FILE *f = fopen(path, "wb");

    if (!f)
        return false;

    fputs("data: {\"choices\":[{\"delta\":{\"content\":\"hello\"}}]}\n\n", f);
    fputs("data: [DONE]\n\n", f);
    fclose(f);

    return setenv("KNOT_FIXTURE", path, 1) == 0;
}

/* One call through the tool's own entry points, with its output captured. */
static knot_tool_rc_t call(const char *json, char *captured, size_t cap, size_t *got)
{
    knot_args_t args;
    uint16_t len = 0;
    bool truncated = false;

    args.json = json;
    args.len = strlen(json);

    knot_tools_sink(captured, (uint16_t)cap, &len, &truncated, NULL);

    knot_tool_rc_t rc = knot_voice_start(&args, NULL);

    for (unsigned i = 0; i < 400u && rc == KNOT_TOOL_RUNNING; i++)
        rc = knot_voicetool_poll(NULL);

    if (got)
        *got = len;

    return rc;
}

static void a_sentence_is_asked_for_and_spoken(void)
{
    char said[512] = "";
    size_t got = 0;

    knot_tool_rc_t rc = call("{\"op\":\"translate\",\"text\":\"the room agreed\","
                             "\"to\":\"German\"}", said, sizeof said, &got);

    probe("the call finishes", rc == KNOT_TOOL_DONE);
    probe("the translation is the answer", strstr(said, "hello") != NULL);
    probe("the answer says it is spoken", strstr(said, "speaking it") != NULL);

    /* The words went into the queue the answer uses, so this turn's own prose
     * will not be said as well. */
    char status[160];

    knot_voice_status(status, sizeof status);
    probe("the words are on the realtime socket", strstr(status, "stream") != NULL);

    /* And the request that went out carried the caller's sentence and the
     * language, and nothing of the board. */
    size_t blen = 0;
    const char *body = knot_host_net_body(&blen);

    probe("the request names the language", body && strstr(body, "German") != NULL);
    probe("the request carries the sentence", body && strstr(body, "the room agreed") != NULL);
    probe("the request carries no tool table", body && strstr(body, "\"tools\"") == NULL);
}

static void a_call_with_no_words_is_refused_without_a_request(void)
{
    char said[256] = "";
    size_t got = 0;

    knot_host_net_body_clear();

    knot_tool_rc_t rc = call("{\"op\":\"translate\"}", said, sizeof said, &got);

    probe("a translate with no text fails", rc == KNOT_TOOL_FAILED);
    probe("the refusal says what is missing", strstr(said, "needs text") != NULL);
    probe("nothing was sent", knot_host_net_body(&got) == NULL || got == 0);
}

int main(void)
{
    if (!boot() || !write_fixture()) {
        fprintf(stderr, "translate: boot failed\n");
        return 1;
    }

    a_sentence_is_asked_for_and_spoken();
    a_call_with_no_words_is_refused_without_a_request();

    if (g_failures) {
        fprintf(stderr, "translate: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("translate: %u checks passed\n", g_checks);
    return 0;
}
