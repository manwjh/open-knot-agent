/* L0: the resource registry — how one page's resources are scheduled against
 * every other page's.
 *
 * This is the authoritative suite for the ten bits in `include/knot/app.h`. It
 * is written the way the guide (`doc/app-development.md`) says a resource suite
 * is: a `boot()` on a temp dir, `app_settle()`/`meeting_start()` to run the
 * loop's poll until a switch or a start lands, and a `release_all()` at the end
 * of every test so one test's hold never leaks into the next.
 *
 * The runtime claims the loop itself makes — TURN around a request, WIRE on a
 * started POST, SPEAKER on the busy edge — live in `turn_test.c` and
 * `voice_queue_test.c`; this suite proves the registry and the page-to-page
 * `base` scheduling the other two build on. */

#include "knot/app.h"
#include "knot/meeting.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/log.h"
#include "knot/loop.h"
#include "knot_internal.h"

#include "host.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

static char g_root[256];

static bool boot(void)
{
    snprintf(g_root, sizeof g_root, "/tmp/knot-res-XXXXXX");

    if (!mkdtemp(g_root)) {
        fprintf(stderr, "res: temp dir failed\n");
        return false;
    }

    knot_host_set_root(g_root);
    knot_host_clock_none(false);
    knot_host_clock_set(1794479400);

    knot_store_t *flash = knot_store_open();

    if (!flash || knot_log_init(flash) != 0)
        return false;
    if (knot_settings_open(knot_host_kv()) != 0)
        return false;

    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;
    knot_core.has_question = false;
    return true;
}

/* The ten bits, in one place. */
static const unsigned ALL_RES = KNOT_RES_MIC | KNOT_RES_ASR | KNOT_RES_WIRE |
                                KNOT_RES_TURN | KNOT_RES_SPEAKER |
                                KNOT_RES_CARD | KNOT_RES_CAMERA |
                                KNOT_RES_PANEL | KNOT_RES_JOURNAL |
                                KNOT_RES_TOOLS;

/* Release every app's every bit, the way the guide's rule requires. */
static void release_all(void)
{
    static const char *const apps[] = {
        "tui", "translate", "meeting", "canvas", "agenda"
    };

    for (size_t i = 0; i < sizeof apps / sizeof apps[0]; i++)
        knot_res_release(apps[i], ALL_RES);
}

/* A direct enter from a meeting returns with the target armed; run the loop's
 * poll until the switch lands. */
static int app_settle(const char *name)
{
    int rc = knot_app_set(name);

    if (rc != 0)
        return rc;

    for (int i = 0; i < 800 && knot_app_pending()[0]; i++)
        knot_app_poll();

    return strcmp(knot_app_name(), name) == 0 ? 0 : -1;
}

/* Enter the meeting page and open its folder, the way a key or the cable does. */
static int meeting_start(void)
{
    if (knot_app_meeting_start() != 0)
        return -1;

    for (int i = 0; i < 800 && (knot_app_pending()[0] || !knot_meeting_on()); i++)
        knot_app_poll();

    return knot_meeting_on() && strcmp(knot_app_name(), "meeting") == 0 ? 0 : -1;
}

/* The names and the declarations are a reading: the table answers every app,
 * and an unknown name answers nothing. */
static void the_declaration_table_reads_back(void)
{
    probe("tui is a station", knot_app_owns("tui"));
    probe("agenda is a station", knot_app_owns("agenda"));
    probe("a clock is a view, not a station", !knot_app_owns("clock"));
    probe("an unknown name is not a station", !knot_app_owns("nonesuch"));

    probe("the agent declares all ten",
          (knot_app_resources("tui") & ALL_RES) == ALL_RES);
    probe("translate declares the microphone",
          (knot_app_resources("translate") & KNOT_RES_MIC) != 0);
    probe("translate declares no camera",
          (knot_app_resources("translate") & KNOT_RES_CAMERA) == 0);
    probe("translate declares no turn",
          (knot_app_resources("translate") & KNOT_RES_TURN) == 0);
    probe("translate declares no speaker",
          (knot_app_resources("translate") & KNOT_RES_SPEAKER) == 0);
    probe("meeting declares no turn",
          (knot_app_resources("meeting") & KNOT_RES_TURN) == 0);
    probe("canvas declares the tools",
          (knot_app_resources("canvas") & KNOT_RES_TOOLS) != 0);
    probe("canvas declares no speaker",
          (knot_app_resources("canvas") & KNOT_RES_SPEAKER) == 0);
    probe("canvas declares no journal",
          (knot_app_resources("canvas") & KNOT_RES_JOURNAL) == 0);
    probe("agenda declares only the panel",
          knot_app_resources("agenda") == KNOT_RES_PANEL);
    probe("an unknown name declares nothing",
          knot_app_resources("nonesuch") == 0);

    probe("the badge is the label",
          strcmp(knot_app_label("tui"), "KNOT") == 0);
    probe("the agenda badge reads",
          strcmp(knot_app_label("agenda"), "AGENDA") == 0);
    probe("an unknown name has no badge",
          strcmp(knot_app_label("nonesuch"), "") == 0);
    probe("an unknown name holds nothing",
          knot_app_held("nonesuch") == 0);
}

/* An exclusive bit has one owner: a second app is refused and told who holds
 * it, and the refusal leaves the second app empty. */
static void an_exclusive_bit_is_one_owner(void)
{
    char why[96];

    (void)app_settle("tui");
    release_all();

    probe("the agent claims the microphone",
          knot_res_claim("tui", KNOT_RES_MIC, why, sizeof why) == 0);
    probe("the claim is held",
          (knot_app_held("tui") & KNOT_RES_MIC) != 0);
    probe("translate is refused the microphone",
          knot_res_claim("translate", KNOT_RES_MIC, why, sizeof why) == -1);
    probe("the refusal names the owner",
          why[0] && strstr(why, "tui") != NULL);
    probe("the refused app holds nothing",
          knot_app_held("translate") == 0);

    (void)knot_res_release("tui", KNOT_RES_MIC);
    probe("the release frees the bit",
          (knot_app_held("tui") & KNOT_RES_MIC) == 0);

    /* Releasing a bit the app does not hold is clipped, not an error. */
    probe("translate now claims the microphone",
          knot_res_claim("translate", KNOT_RES_MIC, why, sizeof why) == 0);
    (void)knot_res_release("translate", KNOT_RES_TURN);   /* not held */
    probe("an unrelated release leaves the hold",
          (knot_app_held("translate") & KNOT_RES_MIC) != 0);
    (void)knot_res_release("translate", KNOT_RES_MIC);

    release_all();
    (void)app_settle("tui");
}

/* A refused claim is atomic: the registry finds every conflict before it takes
 * the first bit, so a mixed claim (one free bit, one held bit) holds nothing. */
static void a_refused_claim_holds_nothing(void)
{
    char why[96];

    (void)app_settle("tui");
    release_all();

    probe("the agent claims mic and asr",
          knot_res_claim("tui", KNOT_RES_MIC | KNOT_RES_ASR, why, sizeof why) == 0);

    /* mic is held by tui, card is free: the whole claim must fail, not half. */
    probe("a mixed claim is refused",
          knot_res_claim("translate", KNOT_RES_MIC | KNOT_RES_CARD,
                         why, sizeof why) == -1);
    probe("the mixed refusal holds nothing at all",
          knot_app_held("translate") == 0);
    probe("the free bit did not leak in",
          (knot_app_held("translate") & KNOT_RES_CARD) == 0);

    /* The free bit alone is granted once the conflict is gone. */
    probe("the free bit alone is granted",
          knot_res_claim("translate", KNOT_RES_CARD, why, sizeof why) == 0);
    probe("the lone claim is held",
          (knot_app_held("translate") & KNOT_RES_CARD) != 0);

    release_all();
    (void)app_settle("tui");
}

/* The two shared bits are reference counted, not owned: any number of apps
 * hold them at once, and one app's release leaves the other's hold. */
static void a_shared_bit_is_reference_counted(void)
{
    char why[96];

    (void)app_settle("tui");
    release_all();

    probe("meeting claims the card",
          knot_res_claim("meeting", KNOT_RES_CARD, why, sizeof why) == 0);
    probe("translate shares the card",
          knot_res_claim("translate", KNOT_RES_CARD, why, sizeof why) == 0);
    probe("a third app shares it too",
          knot_res_claim("tui", KNOT_RES_CARD, why, sizeof why) == 0);

    (void)knot_res_release("meeting", KNOT_RES_CARD);
    probe("one release leaves the other's hold",
          (knot_app_held("translate") & KNOT_RES_CARD) != 0);
    (void)knot_res_release("translate", KNOT_RES_CARD);
    probe("the third hold survives both",
          (knot_app_held("tui") & KNOT_RES_CARD) != 0);
    (void)knot_res_release("tui", KNOT_RES_CARD);
    probe("the last release empties the count",
          knot_app_held("tui") == 0);

    /* The panel is the other shared bit; the passive agenda shares it with the
     * page that is up. */
    probe("agenda claims the panel",
          knot_res_claim("agenda", KNOT_RES_PANEL, why, sizeof why) == 0);
    probe("the agent shares the panel",
          knot_res_claim("tui", KNOT_RES_PANEL, why, sizeof why) == 0);
    (void)knot_res_release("agenda", KNOT_RES_PANEL);
    (void)knot_res_release("tui", KNOT_RES_PANEL);

    release_all();
    (void)app_settle("tui");
}

/* A name that is not an app is answered, never acted on. */
static void an_unknown_name_is_harmless(void)
{
    char why[96] = "";

    (void)app_settle("tui");
    release_all();

    probe("an unknown claim is refused",
          knot_res_claim("nonesuch", KNOT_RES_MIC, why, sizeof why) == -1);
    probe("the refusal says not an app",
          why[0] && strstr(why, "not an app") != NULL);
    (void)knot_res_release("nonesuch", KNOT_RES_MIC);
    probe("an unknown release does nothing",
          knot_app_held("nonesuch") == 0);
    probe("an unknown read is nothing",
          knot_app_resources("nonesuch") == 0 &&
          knot_app_held("nonesuch") == 0);

    release_all();
    (void)app_settle("tui");
}

/* The bits serialize as their words, in bit order, and one bit reads back as
 * its own word. */
static void the_text_names_the_bits(void)
{
    char text[128];

    (void)app_settle("tui");
    release_all();

    probe("three bits read in bit order",
          knot_res_text(KNOT_RES_MIC | KNOT_RES_ASR | KNOT_RES_WIRE,
                        text, sizeof text) == strlen("mic asr wire") &&
          strcmp(text, "mic asr wire") == 0);
    probe("no bit reads none",
          knot_res_text(0, text, sizeof text) == 4 &&
          strcmp(text, "none") == 0);
    probe("all ten read end to end",
          knot_res_text(ALL_RES, text, sizeof text) > 0 &&
          strstr(text, "mic") != NULL && strstr(text, "tools") != NULL);

    probe("one bit is its word",
          strcmp(knot_res_name(KNOT_RES_MIC), "mic") == 0);
    probe("the last bit is its word",
          strcmp(knot_res_name(KNOT_RES_TOOLS), "tools") == 0);
    probe("two bits have no single word",
          strcmp(knot_res_name(KNOT_RES_MIC | KNOT_RES_ASR), "") == 0);
    probe("no bit has no word",
          strcmp(knot_res_name(0), "") == 0);

    release_all();
    (void)app_settle("tui");
}

/* The `base` is what a page holds just by being up: entering claims it,
 * leaving releases it, and a page with base 0 - the passive agenda, or the
 * translate page, whose ear claims the pair on the A key - holds nothing. */
static void a_page_switch_moves_the_base(void)
{
    (void)app_settle("tui");
    release_all();

    probe("translate opens", app_settle("translate") == 0);
    probe("an idle translate page holds nothing",
          knot_app_held("translate") == 0);

    probe("the agent is back", app_settle("tui") == 0);
    probe("leaving released nothing",
          knot_app_held("translate") == 0);

    probe("the canvas opens", app_settle("canvas") == 0);
    probe("the canvas holds mic and asr",
          (knot_app_held("canvas") & (KNOT_RES_MIC | KNOT_RES_ASR)) ==
              (KNOT_RES_MIC | KNOT_RES_ASR));
    probe("the agent is back", app_settle("tui") == 0);
    probe("leaving released the canvas base",
          knot_app_held("canvas") == 0);

    probe("the agenda opens", app_settle("agenda") == 0);
    probe("a passive page holds nothing",
          knot_app_held("agenda") == 0);
    probe("the agent is back", app_settle("tui") == 0);

    release_all();
}

/* The meeting's `base` is guarded by `running`: an idle page holds nothing,
 * the opened folder holds mic and asr, and the close releases them. */
static void the_meeting_holds_only_while_running(void)
{
    (void)app_settle("tui");
    release_all();

    probe("the meeting page opens idle", app_settle("meeting") == 0);
    probe("an idle meeting holds nothing",
          knot_app_held("meeting") == 0);

    probe("a start opens the folder", meeting_start() == 0);
    probe("the open meeting holds mic and asr",
          (knot_app_held("meeting") & (KNOT_RES_MIC | KNOT_RES_ASR)) ==
              (KNOT_RES_MIC | KNOT_RES_ASR));

    probe("a stop is asked", knot_app_meeting_stop() == 0);
    for (int i = 0; i < 800 && knot_app_held("meeting") != 0; i++)
        knot_app_poll();
    probe("the closed meeting releases the pair",
          knot_app_held("meeting") == 0);

    probe("the agent is back", app_settle("tui") == 0);
    release_all();
}

int main(void)
{
    if (!boot()) {
        fprintf(stderr, "res: boot failed\n");
        return 1;
    }

    the_declaration_table_reads_back();
    an_exclusive_bit_is_one_owner();
    a_refused_claim_holds_nothing();
    a_shared_bit_is_reference_counted();
    an_unknown_name_is_harmless();
    the_text_names_the_bits();
    a_page_switch_moves_the_base();
    the_meeting_holds_only_while_running();

    if (g_failures) {
        fprintf(stderr, "res: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("res: %u checks passed\n", g_checks);
    return 0;
}
