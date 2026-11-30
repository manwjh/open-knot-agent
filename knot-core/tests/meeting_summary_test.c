#define _DEFAULT_SOURCE 1

/* L0: the summary a meeting leaves on the page.
 *
 * Ending a meeting asks the model once for a short, one-screen summary of the
 * transcript, shows it on the page, and then removes the folder: nothing is
 * written to the card. This drives that end to end over the fake transport - a
 * meeting is opened, its words are kept, it is closed, the loop poll advances
 * the request, the summary is readable, and the folder is gone. An empty
 * meeting skips the request and removes the folder too. */

#include "knot/meeting.h"

#include "knot/card.h"
#include "knot/config.h"
#include "knot/log.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot_internal.h"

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

static bool contains(const char *hay, const char *needle)
{
    return hay && needle && strstr(hay, needle) != NULL;
}

/* 2026-11-12T10:30:00Z: the meeting's folder is named by the clock. */
#define T0 1794479400

static bool boot(void)
{
    snprintf(g_root, sizeof g_root, "/tmp/knot-meeting-sum-XXXXXX");

    if (!mkdtemp(g_root))
        return false;

    knot_host_set_root(g_root);

    knot_store_t *flash = knot_store_open();

    if (!flash || knot_log_init(flash) != 0)
        return false;
    if (knot_settings_open(knot_host_kv()) != 0)
        return false;

    knot_host_clock_none(false);
    knot_host_clock_set(T0);
    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;
    knot_core.has_question = false;

    knot_core.cfg.url = "http://127.0.0.1/llm";
    knot_core.cfg.auth = "";
    knot_core.cfg.model = "m-test";

    knot_host_net_linked(true);
    return true;
}

static bool fixture(void)
{
    char path[320];

    snprintf(path, sizeof path, "%s/fixture.txt", g_root);

    FILE *f = fopen(path, "wb");

    if (!f)
        return false;

    fputs("data: {\"choices\":[{\"delta\":{\"content\":"
          "\"会议摘要：项目进展正常。\"}}]}\n\n", f);
    fputs("data: [DONE]\n", f);
    fclose(f);

    return setenv("KNOT_FIXTURE", path, 1) == 0;
}

static void a_closed_meeting_is_summarized_and_removed(void)
{
    static const char DIR[] = "/voice/meet/20261112/103000";
    char said[160];
    size_t n = 0;
    char sum[1024];

    probe("summary: a meeting opens", knot_meeting_open(said, sizeof said, &n));
    probe("summary: its words are kept",
          knot_meeting_keep("/voice/rec/20261112/103012.wav",
                            "the room agreed", 15, true));

    knot_meeting_close();
    probe("summary: closing turns the meeting off", !knot_meeting_on());
    probe("summary: the closed meeting is on its ended page",
          knot_meeting_ended());

    /* The summary is between-turn work, driven from the loop's idle step. */
    for (unsigned i = 0; i < 200u && !knot_meeting_summary_ready(); i++) {
        knot_meeting_poll();
        usleep(1000);
    }

    probe("summary: the summary is ready", knot_meeting_summary_ready());
    probe("summary: the ended page stays while the summary shows",
          knot_meeting_ended());
    probe("summary: the summary has the model's words",
          knot_meeting_summary_text(sum, sizeof sum) > 0 &&
          contains(sum, "会议摘要"));
    probe("summary: the folder is removed", !knot_file_exists(DIR));
    probe("summary: the meeting reads off", knot_meeting_status(said, sizeof said) > 0 &&
          contains(said, "off"));
}

static void an_empty_meeting_needs_no_request(void)
{
    static const char DIR[] = "/voice/meet/20261112/103100";
    char said[160];
    size_t n = 0;
    char sum[1024];

    knot_host_clock_set(T0 + 60);              /* 10:31:00: a folder of its own */

    probe("summary: an empty meeting opens", knot_meeting_open(said, sizeof said, &n));
    knot_meeting_close();
    probe("summary: the empty meeting is off", !knot_meeting_on());

    for (unsigned i = 0; i < 16u && !knot_meeting_summary_ready(); i++) {
        knot_meeting_poll();
        usleep(1000);
    }

    probe("summary: the empty meeting needs no model",
          knot_meeting_summary_ready() &&
          knot_meeting_summary_text(sum, sizeof sum) > 0);
    probe("summary: the empty folder is removed", !knot_file_exists(DIR));
}

int main(void)
{
    if (!boot() || !fixture()) {
        fprintf(stderr, "meeting summary: boot failed\n");
        return 1;
    }

    a_closed_meeting_is_summarized_and_removed();
    an_empty_meeting_needs_no_request();

    if (g_failures) {
        fprintf(stderr, "meeting summary: %u of %u failed\n",
                g_failures, g_checks);
        return 1;
    }

    printf("meeting summary: %u checks passed\n", g_checks);
    return 0;
}
