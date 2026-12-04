/* L0: the page is the app.
 *
 * Translate is a two-way conversation: the person's own language is A, the
 * other language is B, and each sentence is translated into the other side.
 * A fresh meeting page comes up idle and a start opens the folder; a paused
 * meeting resumes on entry. Neither one becomes a question, and a turn that is
 * inside a tool is not torn up to make the page change. */

#include "canvas/board.h"
#include "canvas/screentool.h"

#include "app/app_def.h"

#include "knot/app.h"
#include "knot/audio.h"
#include "knot/beat.h"
#include "knot/canvasapp.h"
#include "knot/display.h"
#include "knot/card.h"
#include "knot/clue.h"
#include "knot/console.h"
#include "knot/frame.h"
#include "knot/mic.h"
#include "knot/prompt.h"
#include "knot/translate.h"
#include "knot/meeting.h"
#include "knot/transform.h"
#include "knot/view.h"
#include "knot/web.h"

#include "voice/chat.h"
#include "voice/ear.h"

#include "tools/fstool.h"

#include "knot/config.h"
#include "knot/log.h"
#include "knot/loop.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/tool.h"
#include "knot_internal.h"

#include "host.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned g_checks;
static unsigned g_failures;

/* A direct enter from a meeting returns with the target armed: the loop runs
 * the meeting's stop (the last sentence, the summary, the folder) before the
 * target can be entered. A suite that is not the loop has to run those steps,
 * or it reads the page the transition has not reached yet. */
static int app_settle(const char *name);

static int app_settle(const char *name)
{
    int rc = knot_app_set(name);

    if (rc != 0)
        return rc;

    for (int i = 0; i < 800 && knot_app_pending()[0]; i++)
        knot_app_poll();

    return strcmp(knot_app_name(), name) == 0 ? 0 : -1;
}

/* The page and the folder. A fresh page is idle; this is the start, taken by
 * the loop the way a key would take it. */
static int meeting_start(void)
{
    if (knot_app_meeting_start() != 0)
        return -1;

    for (int i = 0; i < 800 && (knot_app_pending()[0] || !knot_meeting_on()); i++)
        knot_app_poll();

    return knot_meeting_on() && strcmp(knot_app_name(), "meeting") == 0 ? 0 : -1;
}

/* The ended page will not start over until its summary lands. A test meeting
 * with no lines settles on the first poll; one with a line asks the fixture
 * and settles within a few polls. */
static void meeting_settle_summary(void)
{
    for (int i = 0; i < 4000 && !knot_meeting_summary_ready(); i++) {
        knot_meeting_poll();
        if (!knot_meeting_summary_ready())
            usleep(500);
    }
}

/* Leave a meeting for real: stop it first, so the state file is cleared and a
 * later page entry does not resume a meeting this test meant to end. */
static void meeting_teardown(void)
{
    (void)knot_app_meeting_stop();
    for (int i = 0; i < 800 && knot_meeting_on(); i++)
        knot_app_poll();
    meeting_settle_summary();
    (void)app_settle("tui");
}

/* A single press of A waits out the double window before it is a single press,
 * because the board cannot know yet whether a second one is coming. The suite
 * presses, lets go, waits past the window and takes one more sample, which is
 * what the paint task does every 20 ms. */
static void chat_press_once(void)
{
    knot_view_keys(KNOT_KEY_CHAT, KNOT_KEY_CHAT);
    knot_view_keys(0, 0);
    knot_host_clock_advance(350);
    knot_view_keys(0, 0);
}

/* The menu key's click has a shorter window, for the same reason: an interrupt
 * that waits long enough to be a double is not an interrupt. */
static void menu_tap(void)
{
    knot_view_keys(KNOT_KEY_NEXT, KNOT_KEY_NEXT);
    knot_view_keys(0, 0);
    knot_host_clock_advance(250);
    knot_view_keys(0, 0);
}

/* A long press of B: held past the two-second threshold, sampled still down,
 * then released. The long fires on the sample that crosses the threshold. */
static void menu_hold(void)
{
    knot_view_keys(KNOT_KEY_NEXT, KNOT_KEY_NEXT);
    knot_host_clock_advance(2000);
    knot_view_keys(0, KNOT_KEY_NEXT);
    knot_view_keys(0, 0);
}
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
    snprintf(g_root, sizeof g_root, "/tmp/knot-station-XXXXXX");

    if (!mkdtemp(g_root)) {
        fprintf(stderr, "app: temp dir failed\n");
        return false;
    }

    knot_host_set_root(g_root);
    knot_host_mic_attach(true);
    knot_rec_set_root(g_root);
    knot_host_clock_none(false);
    knot_host_clock_set(1794479400);

    knot_store_t *flash = knot_store_open();

    if (!flash || knot_log_init(flash) != 0)
        return false;
    if (knot_settings_open(knot_host_kv()) != 0)
        return false;
    if (knot_rec_prepare() != 0)
        return false;

    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;
    knot_core.has_question = false;
    knot_core.cfg.url = "http://127.0.0.1/llm";
    knot_core.cfg.auth = "";
    knot_core.cfg.model = "m-test";
    return true;
}

static bool write_fixture(void)
{
    char path[320];

    snprintf(path, sizeof path, "%s/fixture.txt", g_root);

    FILE *f = fopen(path, "wb");

    if (!f)
        return false;

    fputs("data: {\"choices\":[{\"delta\":{\"content\":\"the room agreed\"}}]}\n\n", f);
    fputs("data: [DONE]\n\n", f);
    fclose(f);
    return setenv("KNOT_FIXTURE", path, 1) == 0;
}

static void pump_translate(void)
{
    for (unsigned i = 0; i < 2000u &&
         (knot_transform_busy() || knot_translate_rows() == 0 ||
          knot_translate_on()); i++) {
        knot_translate_poll();
        if (knot_transform_busy())
            knot_transform_poll();
        knot_translate_poll();

        char dst[96];

        const int latest = knot_translate_rows() - 1;

        if (latest >= 0 &&
            knot_translate_row(latest, NULL, 0, dst, sizeof dst) > 0 && dst[0])
            break;
    }
}

static void two_way_translate(void)
{
    char src[96];
    char dst[96];
    const char *sentence = "the room agreed";

    probe("translate is a station", knot_app_owns("translate"));
    probe("the page enters it", app_settle("translate") == 0);
    probe("the station is translate", strcmp(knot_app_name(), "translate") == 0);
    probe("the agent is not up", !knot_app_is_agent());
    probe("the app is on", knot_translate_on());

    /* The person's own language is a page state seeded from `owner.lang`; the
     * other side is named here by hand because this suite has no recognizer
     * session to hear one. */
    probe("the person's language is set",
          knot_translate_lang_own_set("English"));
    probe("the other language is set", knot_translate_lang_other_set("Chinese"));
    probe("the two languages read back",
          strcmp(knot_translate_lang_own(), "English") == 0 &&
          strcmp(knot_translate_lang_other(), "Chinese") == 0);
    probe("a name with a mark is refused",
          !knot_translate_lang_own_set("German!"));
    probe("an empty name is refused", !knot_translate_lang_own_set(""));
    probe("the refused name did not stick",
          strcmp(knot_translate_lang_own(), "English") == 0);

    char hear[32];

    /* The page enters idle: the ear is closed until the A key opens it. */
    probe("the page enters with the ear closed", !knot_translate_listening());
    probe("the A key opens the ear", knot_translate_input(true));
    knot_translate_hear("the ", 4, false);
    knot_translate_hear("the room", 8, false);
    probe("a partial grows by the new words",
          knot_translate_hearing(hear, sizeof hear) == strlen("the room") &&
          strcmp(hear, "the room") == 0);

    /* Finals join one input in order; the next draft replaces only the
     * unsettled suffix, and a repeated final does not append itself twice. */
    knot_translate_hear("the room ", 9, true);
    knot_translate_hear("ag", 2, false);
    knot_translate_hear("agreed", 6, true);
    knot_translate_hear("agreed", 6, true);
    probe("the joined draft is the whole input",
          knot_translate_hearing(hear, sizeof hear) == strlen(sentence) &&
          strcmp(hear, sentence) == 0);

    /* The A key confirms the joined sentences. With no heard language the
     * sentence lands in A. */
    probe("the A key confirms the sentence", knot_translate_input(false));
    knot_translate_poll();
    probe("the sentence is on the glass", knot_translate_rows() == 1);
    probe("it landed in A", knot_translate_side_rows(0) == 1 &&
          knot_translate_side_rows(1) == 0);

    pump_translate();

    memset(src, 0, sizeof src);
    memset(dst, 0, sizeof dst);
    probe("the row is the sentence",
          knot_translate_side_row(0, 0, src, sizeof src, dst, sizeof dst) > 0 &&
          strcmp(src, sentence) == 0);
    probe("the answer is the translation", strcmp(dst, "the room agreed") == 0);
    probe("and it is not a refusal", !knot_translate_fault(0));
    probe("a spoken sentence keeps the voice channel",
          knot_translate_source(0) == KNOT_TRANSLATE_VOICE);
    probe("the first exchange has the first sequence number",
          knot_translate_seq(0) == 0 && knot_translate_seq(1) == -1);

    size_t blen = 0;
    const char *body = knot_host_net_body(&blen);

    probe("a request went out", blen > 0 && body != NULL);
    probe("the prompt translates A into B",
          body && strstr(body, "Translate the user's text into Chinese") != NULL);
    probe("the sentence is the user line",
          body && strstr(body, sentence) != NULL);
    probe("no tool table rode along", body && strstr(body, "\"tools\"") == NULL);
    probe("no skills rode along", body && strstr(body, "SKILL") == NULL);

    /* The page's second way in is a typed sentence. It joins A's transcript and
     * carries its own channel, so the glass can draw it differently from what
     * was heard. */
    probe("a typed sentence is taken", knot_translate_type("bonjour", 7));
    probe("it waits for the loop to give it a row",
          knot_translate_rows() == 1);
    probe("a second typed sentence waits in the same slot",
          !knot_translate_type("encore", 6));

    knot_translate_poll();

    probe("it is a second line", knot_translate_rows() == 2);
    probe("it keeps the text channel",
          knot_translate_source(1) == KNOT_TRANSLATE_TEXT);
    probe("a sentence already in flight refuses the next",
          !knot_translate_type("encore", 6));

    pump_translate();

    memset(src, 0, sizeof src);
    memset(dst, 0, sizeof dst);
    probe("the typed sentence is translated",
          knot_translate_row(1, src, sizeof src, dst, sizeof dst) > 0 &&
          strcmp(src, "bonjour") == 0 &&
          strcmp(dst, "the room agreed") == 0);
    probe("its channel survives the answer",
          knot_translate_source(1) == KNOT_TRANSLATE_TEXT);
    probe("the second exchange follows on the shared timeline",
          knot_translate_seq(1) == 1);

    /* With the ear closed the page is idle: a sentence offered is dropped,
     * because only the A key (or a typed sentence) starts an exchange. */
    int rows = knot_translate_rows();
    knot_translate_hear("drop me while idle", 19, true);
    probe("an idle page drops the sentence", knot_translate_rows() == rows);

    probe("an empty typed sentence is refused",
          !knot_translate_type("", 0));

    char long_text[KNOT_TRANSLATE_TEXT_MAX + 2u];

    memset(long_text, 'a', sizeof long_text - 1u);
    long_text[sizeof long_text - 1u] = '\0';
    probe("a sentence over the row's room is refused",
          !knot_translate_type(long_text, KNOT_TRANSLATE_TEXT_MAX + 1u));
    probe("a truncated typed sentence is refused",
          !knot_translate_type("\xe4\xb8", 2));

    probe("the sentence is not a question",
          !knot_wire_ask_text(sentence, strlen(sentence)));
    probe("and no turn started", !knot_core.has_question &&
          knot_core.state == KNOT_STATE_IDLE);
}

static void a_failed_translation_frees_the_queue(void)
{
    char dst[96] = "";
    char fixture[320];

    probe("failure: translate opens", app_settle("translate") == 0);
    probe("failure: languages are ready",
          knot_translate_lang_own_set("English") &&
          knot_translate_lang_other_set("Chinese"));

    /* A transport refusal completes this exchange as a fault. It must not
     * leave the one-slot queue stuck and refuse every later sentence. */
    unsetenv("KNOT_FIXTURE");
    probe("a sentence before an outage is taken",
          knot_translate_type("offline", 7));
    knot_translate_poll();

    const int failed = knot_translate_rows() - 1;

    probe("the failed start leaves a fault on its own row",
          failed >= 0 && knot_translate_fault(failed) &&
          knot_translate_row(failed, NULL, 0, dst, sizeof dst) > 0 && dst[0]);
    probe("a failed start does not block the next sentence",
          knot_translate_type("afterwards", 10));

    snprintf(fixture, sizeof fixture, "%s/fixture.txt", g_root);
    (void)setenv("KNOT_FIXTURE", fixture, 1);
    knot_translate_interrupt();
    (void)app_settle("tui");
}

static void translate_stop_keeps_the_page_usable(void)
{
    probe("stop: translate opens", app_settle("translate") == 0);
    probe("stop: the ear opens", knot_translate_input(true));
    knot_translate_hear("stop me", 7, true);
    app_translate_stop();

    probe("stop: the page stays on", knot_translate_on());
    probe("stop: the ear is closed", !knot_translate_listening());
    probe("stop: a new input can start", knot_translate_input(true));
    (void)app_settle("tui");
    probe("stop: a closed page refuses a web language change",
          !knot_translate_lang_own_request("German"));
}

static bool file_has(const char *path, const char *a, const char *b)
{
    knot_file_t *f = knot_file_open(path);
    char buf[1024];
    long n;

    if (!f)
        return false;

    n = knot_file_read(f, 0, buf, sizeof buf - 1);
    knot_file_close(f);

    if (n < 0)
        return false;

    buf[n] = '\0';
    return strstr(buf, a) != NULL && (b == NULL || strstr(buf, b) != NULL);
}

static void a_quiet_page_leaves_nothing(void)
{
    probe("an empty translation opens", app_settle("translate") == 0);
    probe("and closes", app_settle("tui") == 0);
    probe("no clue was written", !knot_file_exists("voice/events.txt"));
    probe("no translation file was written",
          !knot_file_exists("/voice/tr/20261112/103000.txt"));
}

static void meeting_is_the_page(void)
{
    probe("leaving translate", app_settle("tui") == 0);
    probe("the translation is on the card",
          file_has("/voice/tr/20261112/103000.txt", "A English / B Chinese",
                   "A> the room agreed"));
    probe("and the translation is the pair",
          file_has("/voice/tr/20261112/103000.txt", "= the room agreed", NULL));
    probe("translate is off", !knot_translate_on());
    probe("the agent is back", knot_app_is_agent());

    probe("the meeting page opens idle", app_settle("meeting") == 0);
    probe("a meeting is not on yet", !knot_meeting_on());
    probe("the station is meeting", strcmp(knot_app_name(), "meeting") == 0);
    probe("a start opens the meeting", meeting_start() == 0);
    probe("a meeting is on", knot_meeting_on());

    probe("the words are a line of minutes",
          knot_meeting_keep("/voice/rec/20261112/103012.wav",
                            "the room agreed", 15, true));
    probe("the page can read that line", knot_meeting_rows() == 1);

    char line[96];

    probe("the line is the words",
          knot_meeting_row(0, line, sizeof line) > 0 &&
          strstr(line, "the room agreed") != NULL);

    /* Leaving the page pauses, not stops: the folder and its state file stay,
     * and a meeting never writes a clue - open, paused or closed. */
    probe("back to the agent pauses it", app_settle("tui") == 0);
    probe("the meeting is off while paused", !knot_meeting_on());
    probe("the paused meeting keeps its folder", knot_meeting_paused());
    probe("a meeting writes no clue",
          !file_has("voice/events.txt", "Meeting", NULL));

    /* Re-entering resumes the same folder. */
    probe("the meeting page comes back", app_settle("meeting") == 0);
    probe("the paused meeting resumes", knot_meeting_on());
    probe("the resumed page still reads the line", knot_meeting_rows() == 1);

    /* Only a stop ends the meeting; a short press or a leave only pauses. */
    meeting_teardown();

    /* The clue list still names the translation, never the meeting. */
    char clues[480];

    probe("a prompt can read the clues",
          knot_clue_recent(clues, sizeof clues) > 0 &&
          strstr(clues, "Translate 2026-11-12 10:30:00") != NULL &&
          !strstr(clues, "Meeting"));
}

static void a_tool_is_not_torn(void)
{
    knot_core.state = KNOT_STATE_EXECUTE;
    knot_core.has_question = true;
    knot_core.ready = true;

    probe("the page changes during a tool", app_settle("translate") == 0);
    probe("the tool's state is still EXECUTE",
          knot_core.state == KNOT_STATE_EXECUTE);
    probe("translate is on anyway", knot_translate_on());

    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    (void)app_settle("tui");
}

static void a_key_can_leave(void)
{
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;

    probe("translate is up", app_settle("translate") == 0 && knot_translate_on());
    probe("the key asks for the agent", knot_app_request("tui") == 0);
    probe("that ask is the agent", knot_app_is_agent());

    knot_app_poll();

    probe("the loop left translate",
          !knot_translate_on() && strcmp(knot_app_name(), "tui") == 0);

    /* The meeting page opens without a clock. A start is what needs one: a
     * folder with no time is refused, and that refusal must not leave the
     * person on translate. */
    probe("translate again", app_settle("translate") == 0);
    knot_host_clock_none(true);
    probe("the key asks for the meeting page", knot_app_request("meeting") == 0);

    knot_app_poll();

    probe("the meeting page opens idle without a clock",
          strcmp(knot_app_name(), "meeting") == 0 && !knot_translate_on() &&
          !knot_meeting_on());

    probe("a start on the idle page is asked", knot_app_meeting_start() == 0);
    knot_app_poll();
    probe("a refused start leaves the idle page up",
          strcmp(knot_app_name(), "meeting") == 0 && !knot_meeting_on() &&
          knot_app_why()[0] != '\0');

    probe("translate is up again", app_settle("translate") == 0);
    probe("a start without a clock is asked", knot_app_meeting_start() == 0);
    knot_app_poll();

    probe("a refused start returns to the agent",
          strcmp(knot_app_name(), "tui") == 0 && !knot_translate_on() &&
          !knot_meeting_on() && knot_app_why()[0] != '\0');
    knot_host_clock_none(false);
}

static void the_agent_policy_is_capped(void)
{
    /* Over the widest policy cap (`KNOT_PROMPT_AGENTS_MAX`), so boot has to put
     * the firmware copy back. */
    char policy[5000];
    knot_file_t *f;
    long n;

    memset(policy, 'A', sizeof policy);

    /* A policy past its cap is not in the request. Boot puts the firmware
     * copy back, and that copy is what tells the agent how to behave. */
    probe("an over-cap policy is planted",
          knot_file_write(KNOT_PROMPT_AGENTS_PATH, policy, sizeof policy) ==
          (long)sizeof policy);
    knot_card_init(NULL, NULL);
    f = knot_file_open(KNOT_PROMPT_AGENTS_PATH);
    n = f ? knot_file_read(f, 0, policy, sizeof policy - 1) : -1;
    if (f)
        knot_file_close(f);
    if (n > 0)
        policy[n] = '\0';
    probe("boot put the firmware policy back",
          n > 0 && n <= (long)KNOT_PROMPT_AGENTS_MAX &&
          strstr(policy, "translate") != NULL);
    probe("the policy loads into a request",
          knot_prompt_audit() == 0 &&
          knot_prompt_loaded_bytes(KNOT_PROMPT_AGENTS_PATH) == (uint16_t)n);
}

static void a_menu_key_holds_to_switch(void)
{
    (void)app_settle("tui");
    (void)knot_view_scale_set(1);

    menu_tap();
    probe("a tap stays on the agent", strcmp(knot_app_name(), "tui") == 0);
    probe("a tap leaves the reading size alone", knot_view_scale() == 1);

    menu_tap();
    probe("a second tap still leaves it alone", knot_view_scale() == 1);

    knot_view_keys(KNOT_KEY_NEXT, KNOT_KEY_NEXT);
    knot_host_clock_advance(2000);
    knot_view_keys(0, KNOT_KEY_NEXT);
    probe("two seconds stays on the agent", knot_app_is_agent());
    knot_app_poll();
    probe("the hold does not open another app",
          strcmp(knot_app_name(), "tui") == 0);

    knot_view_keys(0, 0);
    probe("letting go is not a second tap", knot_view_scale() == 1);

    (void)app_settle("tui");
}

static void a_key_waits_for_the_loop(void)
{
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;

    probe("a key asks for the meeting page", knot_app_request("meeting") == 0);
    probe("the ask is not the agent", !knot_app_is_agent());
    probe("the page can see the ask", strcmp(knot_app_pending(), "meeting") == 0);

    knot_app_poll();

    probe("the page is up and idle",
          strcmp(knot_app_name(), "meeting") == 0 && !knot_meeting_on());
    probe("the ask is taken", knot_app_pending()[0] == '\0');

    probe("a start asks the loop to open it", knot_app_meeting_start() == 0);
    probe("the meeting is not open until the loop", !knot_meeting_on());
    probe("a start is starting", knot_app_state("meeting") == KNOT_APP_STARTING);

    knot_app_poll();

    probe("the loop opened it", knot_meeting_on());
    probe("the station stayed", strcmp(knot_app_name(), "meeting") == 0);

    meeting_teardown();
}

/* On the meeting page, A short is the ear - it opens a take and closes an open
 * one into a pause - and B short is the page's own pause/resume. Neither stops:
 * only B long (the app's stop) or the cable's `off` frame ends the meeting. */
static void a_meeting_key_pauses(void)
{
    static const char *const off = "{\"t\":\"meeting\",\"v\":\"off\"}";
    static const char *const on = "{\"t\":\"meeting\",\"v\":\"on\"}";

    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;

    probe("the meeting page opens idle for the keys", app_settle("meeting") == 0);
    probe("the idle page has no folder yet", !knot_meeting_on());

    chat_press_once();
    probe("A short on the idle page is a start",
          knot_app_state("meeting") == KNOT_APP_STARTING);
    knot_app_poll();
    probe("A short opens the meeting", knot_meeting_on());
    probe("A short does not open the chat", !knot_chat_on());

    /* The same key closes the ear: the take pauses, the folder stays. */
    chat_press_once();
    knot_app_poll();
    probe("A short on the open meeting pauses it",
          !knot_meeting_on() && knot_meeting_paused());

    chat_press_once();
    knot_app_poll();
    probe("A short again resumes the paused meeting", knot_meeting_on());

    menu_tap();
    knot_app_poll();
    probe("B short on the open meeting pauses it",
          !knot_meeting_on() && knot_meeting_paused());

    menu_tap();
    knot_app_poll();
    probe("B short again resumes the meeting", knot_meeting_on());

    /* B long on a recording meeting does nothing either: only the non-recording
     * states end. */
    menu_hold();
    knot_app_poll();
    probe("B long on a recording meeting does not end it", knot_meeting_on());

    /* Pause first, then B long ends and leaves the ended page. */
    menu_tap();
    knot_app_poll();
    probe("B short pauses for the hold", knot_meeting_paused());

    menu_hold();
    knot_app_poll();
    probe("B long on the paused meeting ends it",
          !knot_meeting_on() && knot_meeting_ended());
    probe("the meeting page stays up",
          strcmp(knot_app_name(), "meeting") == 0);

    /* The summary is the page's last words: until it lands, the ear refuses to
     * open rather than clearing the page under the reader. An empty meeting has
     * no words, so the loop's first poll settles it at once. */
    chat_press_once();
    knot_app_poll();
    probe("A short before the summary is refused",
          !knot_meeting_on() && knot_app_why()[0] != '\0');
    meeting_settle_summary();
    probe("the summary has landed", knot_meeting_summary_ready());

    /* The ear opens the next meeting now that the page is settled, and the
     * link's off frame ends a recording meeting too. */
    chat_press_once();
    knot_app_poll();
    probe("A short starts the next meeting after the summary", knot_meeting_on());

    knot_wire_feed(off, strlen(off));
    knot_app_poll();
    probe("the link's off frame closes it", !knot_meeting_on());
    probe("a closed meeting is not paused", !knot_meeting_paused());
    meeting_settle_summary();

    knot_wire_feed(on, strlen(on));
    knot_app_poll();
    probe("the link's on frame opens it again", knot_meeting_on());
    probe("the reopened meeting starts with a clear page",
          knot_meeting_rows() == 0);

    knot_wire_feed(off, strlen(off));
    knot_app_poll();
    probe("the link's off frame closes it again", !knot_meeting_on());

    meeting_settle_summary();
    (void)app_settle("tui");
}

/* The ended page is a state of its own: once its summary has landed, A short or
 * B long starts the next meeting, the same gestures that closed it. While the
 * summary is still being written a start is refused and the page is left
 * alone. */
static void long_b_on_the_ended_page_starts_the_next(void)
{
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;

    probe("ended: the meeting page opens idle", app_settle("meeting") == 0);
    probe("ended: a start opens the meeting", meeting_start() == 0);

    /* B long on a recording meeting does not end it: pause first. */
    menu_hold();
    knot_app_poll();
    probe("ended: B long on a recording meeting does nothing", knot_meeting_on());

    /* Pause, then B long ends and leaves the ended page. */
    menu_tap();
    knot_app_poll();
    probe("ended: the meeting is paused", knot_meeting_paused());

    menu_hold();
    knot_app_poll();
    probe("ended: B long on the paused meeting ends it",
          !knot_meeting_on() && knot_meeting_ended());

    /* The summary is owed: no gesture may clear the page before it lands. */
    probe("ended: a start waits for the summary", knot_app_meeting_start() != 0);
    meeting_settle_summary();
    probe("ended: the summary has landed", knot_meeting_summary_ready());

    /* B long again on the ended page starts the next meeting. */
    menu_hold();
    knot_app_poll();
    probe("ended: B long again starts the next meeting", knot_meeting_on());
    probe("ended: the next meeting is not the ended page", !knot_meeting_ended());

    meeting_teardown();
}


/* The page's lifecycle is one word for the cable and one four-cell code. The
 * page may say `off` while it is still up: the service is what the state
 * names. What the page is doing is its own status row, not a global word. */
static void a_state_language_is_one_line(void)
{
    knot_app_state_t state;

    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;

    probe("state: translate opens", app_settle("translate") == 0);
    state = knot_app_state("translate");
    probe("state: an idle translate page is off", state == KNOT_APP_OFF);
    probe("resources: an idle page holds nothing", knot_app_held("translate") == 0);
    probe("state: the word is off", strcmp(knot_app_state_name(state), "off") == 0);
    probe("state: the bar code is off", strcmp(knot_app_state_code(state), "off") == 0);

    /* The A key opens the ear, and only the open ear claims the microphone and
     * the recognizer - dynamically, not on entry. */
    probe("state: the A key opens the ear", knot_translate_input(true));
    state = knot_app_state("translate");
    probe("state: listening is on", state == KNOT_APP_ON);
    probe("resources: listening holds mic and asr",
          (knot_app_held("translate") & (KNOT_RES_MIC | KNOT_RES_ASR)) ==
              (KNOT_RES_MIC | KNOT_RES_ASR));
    probe("state: the word is on", strcmp(knot_app_state_name(state), "on") == 0);
    probe("state: the bar code is on", strcmp(knot_app_state_code(state), "on") == 0);

    probe("state: back to the agent", app_settle("tui") == 0);
    state = knot_app_state("translate");
    probe("state: translate is off", state == KNOT_APP_OFF);
    probe("resources: leaving released the pair", knot_app_held("translate") == 0);
    state = knot_app_state(NULL);
    probe("state: NULL reads the current page's on", state == KNOT_APP_ON);

    probe("state: the meeting page opens idle", app_settle("meeting") == 0);
    state = knot_app_state("meeting");
    probe("state: an idle meeting page is off", state == KNOT_APP_OFF);
    probe("resources: an idle meeting holds nothing",
          knot_app_held("meeting") == 0);

    probe("state: a start opens the meeting", meeting_start() == 0);
    state = knot_app_state("meeting");
    probe("state: meeting is on", state == KNOT_APP_ON);
    probe("resources: the meeting holds mic and asr",
          (knot_app_held("meeting") & (KNOT_RES_MIC | KNOT_RES_ASR)) ==
              (KNOT_RES_MIC | KNOT_RES_ASR));

    probe("state: meeting stops", knot_app_meeting_stop() == 0);
    knot_app_poll();
    state = knot_app_state("meeting");
    probe("state: a closing meeting is stopping or off",
          state == KNOT_APP_STOPPING || state == KNOT_APP_OFF);

    meeting_settle_summary();
    (void)app_settle("tui");
}

/* A declaration is a reading; the registry is what refuses a second app the
 * microphone and names the owner. Shared bits are granted to both. */
static void words_change_the_page(void)
{
    const char *mode = NULL;
    bool only = false;
    const char *meeting = "切换到会议模式";
    const char *draw = "在白板上画一个红色的圆";
    const char *cat = "画一个小猫";
    char stat[240];
    const char *notes = "会议纪要里说了什么";
    const char *tr = "翻译这句话";

    probe("a meeting sentence is only that page",
          knot_page_from_words(meeting, strlen(meeting), &mode, &only) &&
          mode && strcmp(mode, "meeting") == 0 && only);
    probe("a named shape is drawn from the words",
          knot_page_from_words(draw, strlen(draw), &mode, &only) &&
          mode && strcmp(mode, "draw") == 0 && only);
    probe("two shapes are a question for the canvas, not one draw",
          knot_page_from_words("画一个黄色的方块和一个红色的圆",
                               strlen("画一个黄色的方块和一个红色的圆"),
                               &mode, &only) &&
          mode && strcmp(mode, "canvas") == 0 && !only);
    probe("a stroke with a follow-up is a question, not a draw",
          knot_page_from_words("画一个圆，画完查一下一共几个形状",
                               strlen("画一个圆，画完查一下一共几个形状"),
                               &mode, &only) &&
          mode && strcmp(mode, "canvas") == 0 && !only);
    probe("a picture with no shape stays a question",
          knot_page_from_words(cat, strlen(cat), &mode, &only) &&
          mode && strcmp(mode, "canvas") == 0 && !only);
    probe("clear is the picture, not a turn",
          knot_page_from_words("清空", strlen("清空"), &mode, &only) &&
          mode && strcmp(mode, "clear") == 0 && only);
    probe("a spoken clear keeps its period and is still the clear",
          knot_page_from_words("清空白板。", strlen("清空白板。"), &mode, &only) &&
          mode && strcmp(mode, "clear") == 0 && only);
    probe("exit leaves the picture",
          knot_page_from_words("退出", strlen("退出"), &mode, &only) &&
          mode && strcmp(mode, "away") == 0 && only);
    probe("a spoken exit keeps its period",
          knot_page_from_words("退出。", strlen("退出。"), &mode, &only) &&
          mode && strcmp(mode, "away") == 0 && only);
    probe("a spoken whiteboard still enters the canvas app",
          knot_page_from_words("切换到白板。", strlen("切换到白板。"), &mode, &only) &&
          mode && strcmp(mode, "canvas") == 0 && only);
    probe("a spoken circle is the same draw as a typed one",
          knot_page_from_words("画了一个圆。", strlen("画了一个圆。"), &mode, &only) &&
          mode && strcmp(mode, "draw") == 0 && only);
    probe("saying just that it was drawn brings the board forward",
          knot_page_from_words("画了。", strlen("画了。"), &mode, &only) &&
          mode && strcmp(mode, "canvas") == 0 && only);
    probe("return leaves the picture",
          knot_page_from_words("返回", strlen("返回"), &mode, &only) &&
          mode && strcmp(mode, "away") == 0 && only);
    probe("leaving a meeting is not the picture",
          !knot_page_from_words("退出会议", strlen("退出会议"), &mode, &only));
    probe("minutes are not a page change",
          !knot_page_from_words(notes, strlen(notes), &mode, &only));
    probe("translate this sentence is not the translate page",
          !knot_page_from_words(tr, strlen(tr), &mode, &only));

    /* The clock and the agenda pages, by each of their synonyms. "时间" is the
     * one the registry first shipped with; "时钟" is the word a person says. */
    probe("the clock page opens by 时间",
          knot_page_from_words("打开时间", strlen("打开时间"), &mode, &only) &&
          mode && strcmp(mode, "clock") == 0 && only);
    probe("the clock page opens by 时钟",
          knot_page_from_words("切换到时钟", strlen("切换到时钟"), &mode, &only) &&
          mode && strcmp(mode, "clock") == 0 && only);
    probe("the agenda page opens by 日程",
          knot_page_from_words("打开日程", strlen("打开日程"), &mode, &only) &&
          mode && strcmp(mode, "agenda") == 0 && only);
    probe("the agenda page opens by 日程安排",
          knot_page_from_words("切换到日程安排", strlen("切换到日程安排"), &mode, &only) &&
          mode && strcmp(mode, "agenda") == 0 && only);
    probe("the agenda page opens by 待办",
          knot_page_from_words("打开待办", strlen("打开待办"), &mode, &only) &&
          mode && strcmp(mode, "agenda") == 0 && only);
    /* A longer synonym cuts before the short one it contains: "日程安排" must
     * not leave "安排" behind and read as a question. */
    probe("a long synonym leaves nothing behind",
          knot_page_from_words("日程安排", strlen("日程安排"), &mode, &only) &&
          mode && strcmp(mode, "agenda") == 0 && only);
    probe("asking to add a todo is a question, not the page",
          !knot_page_from_words("帮我记一个待办", strlen("帮我记一个待办"), &mode, &only));

    knot_host_display_attach(true);
    (void)knot_view_start(NULL);
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;
    probe("the agent page is up", app_settle("tui") == 0);
    probe("the meeting words open the meeting page",
          knot_wire_ask_text(meeting, strlen(meeting)));
    probe("and they are not a question",
          strcmp(knot_app_name(), "meeting") == 0 && !knot_meeting_on() &&
          !knot_core.has_question && knot_core.state == KNOT_STATE_IDLE);

    probe("the agent is back", app_settle("tui") == 0);
    probe("the drawing words are taken",
          knot_wire_ask_text(draw, strlen(draw)));
    knot_canvas_board_stat(0, 0, stat, sizeof stat);
    probe("the red circle is on the canvas app and no turn opened",
          knot_view_picture_front() && !knot_core.has_question &&
          strcmp(knot_app_name(), "canvas") == 0 &&
          strstr(stat, "circle") != NULL);

    /* A spoken shape, said while the canvas page is already up, is the board's
     * own act too: it draws right here and does not become a question for the
     * model. */
    probe("a spoken circle on the canvas page draws without a turn",
          knot_wire_ask_text("画了一个圆。", strlen("画了一个圆。")) &&
          !knot_wire_page_busy() && knot_view_picture_front() &&
          !knot_core.has_question);
    knot_canvas_board_stat(0, 0, stat, sizeof stat);
    probe("the spoken circle on the canvas page landed",
          strstr(stat, "circle") != NULL);

    /* The spoken draw is a local command on the agent page too: leave the
     * canvas app, and the words draw without opening a turn. */
    probe("the agent is back for a spoken circle", app_settle("tui") == 0);
    probe("a spoken circle is taken the same way",
          knot_wire_ask_text("画了一个圆。", strlen("画了一个圆。")) &&
          !knot_wire_page_busy() && knot_view_picture_front() &&
          !knot_core.has_question);
    knot_canvas_board_stat(0, 0, stat, sizeof stat);
    probe("the spoken circle was drawn, not read",
          strstr(stat, "circle") != NULL);

    probe("the agent is back for a clear", app_settle("tui") == 0);
    probe("clear empties the picture and leaves it up",
          knot_wire_ask_text("清空", strlen("清空")) &&
          knot_view_picture_front() && !knot_core.has_question);
    probe("a spoken clear does not open a turn",
          knot_wire_ask_text("清空白板。", strlen("清空白板。")) &&
          knot_view_picture_front() && !knot_core.has_question);
    knot_canvas_board_stat(0, 0, stat, sizeof stat);
    probe("clear left no shape", strstr(stat, "0 shapes") != NULL);

    /* Leaving the canvas app is the away command, said from the page itself. */
    probe("exit puts the picture behind",
          knot_wire_ask_text("退出", strlen("退出")) &&
          !knot_view_picture_front() && !knot_core.has_question);
    probe("saying draw brings the board forward without a reading",
          knot_wire_ask_text("画了。", strlen("画了。")) &&
          !knot_wire_page_busy() && knot_view_picture_front() &&
          !knot_core.has_question);

    probe("a shape with no name still opens a question",
          knot_wire_ask_text(cat, strlen(cat)) &&
          knot_view_picture_front() && knot_core.has_question);
    knot_loop_cancel();
    knot_loop_advance();
    probe("that question is dropped", !knot_core.has_question);

    probe("the agent is back before naming the board", app_settle("tui") == 0);
    {
        const char *board = "切换到画板";
        const char *away = "关掉画板";

        probe("the whiteboard is its own app",
              knot_page_from_words(board, strlen(board), &mode, &only) &&
              mode && strcmp(mode, "canvas") == 0 && only);
        probe("the words enter the canvas app",
              knot_wire_ask_text(board, strlen(board)) &&
              knot_view_picture_front() && strcmp(knot_app_name(), "canvas") == 0 &&
              !knot_core.has_question);

        probe("the agent is back before leaving the board", app_settle("tui") == 0);
        probe("putting the whiteboard away is not a page",
              knot_page_from_words(away, strlen(away), &mode, &only) &&
              mode && strcmp(mode, "away") == 0 && only);
        probe("the words leave the canvas app for the conversation",
              knot_wire_ask_text(away, strlen(away)) &&
              !knot_view_picture_front() && strcmp(knot_app_name(), "tui") == 0 &&
              !knot_core.has_question);
    }

    (void)app_settle("tui");
}

static void a_declaration_is_a_reading(void)
{
    char why[96];
    char text[96];
    unsigned all = KNOT_RES_MIC | KNOT_RES_ASR | KNOT_RES_WIRE | KNOT_RES_TURN |
                   KNOT_RES_SPEAKER | KNOT_RES_CARD | KNOT_RES_CAMERA |
                   KNOT_RES_PANEL | KNOT_RES_JOURNAL | KNOT_RES_TOOLS;

    (void)app_settle("tui");
    knot_res_release("tui", all);
    knot_res_release("translate", all);
    knot_res_release("meeting", all);

    probe("resources: the agent declares all ten",
          (knot_app_resources("tui") & all) == all);
    probe("resources: translate declares the microphone",
          (knot_app_resources("translate") & KNOT_RES_MIC) != 0);
    probe("resources: translate does not declare a camera",
          (knot_app_resources("translate") & KNOT_RES_CAMERA) == 0);
    probe("resources: meeting does not declare a turn",
          (knot_app_resources("meeting") & KNOT_RES_TURN) == 0);

    probe("resources: meeting claims mic and asr",
          knot_res_claim("meeting", KNOT_RES_MIC | KNOT_RES_ASR,
                         why, sizeof why) == 0);
    probe("resources: the claim is held",
          (knot_app_held("meeting") & (KNOT_RES_MIC | KNOT_RES_ASR)) ==
              (KNOT_RES_MIC | KNOT_RES_ASR));

    probe("resources: translate is refused the mic",
          knot_res_claim("translate", KNOT_RES_MIC, why, sizeof why) == -1);
    probe("resources: the refusal names the owner",
          why[0] && strstr(why, "meeting") != NULL);
    probe("resources: an undeclared bit is refused",
          knot_res_claim("translate", KNOT_RES_TURN, why, sizeof why) == -1);

    knot_res_release("meeting", KNOT_RES_MIC | KNOT_RES_ASR);
    probe("resources: the release is empty", knot_app_held("meeting") == 0);
    probe("resources: translate may claim now",
          knot_res_claim("translate", KNOT_RES_MIC | KNOT_RES_ASR,
                         why, sizeof why) == 0);

    probe("resources: meeting may share the card",
          knot_res_claim("meeting", KNOT_RES_CARD, why, sizeof why) == 0);
    probe("resources: translate may share the card",
          knot_res_claim("translate", KNOT_RES_CARD, why, sizeof why) == 0);

    probe("resources: the text is the words in bit order",
          knot_res_text(KNOT_RES_MIC | KNOT_RES_ASR | KNOT_RES_WIRE,
                        text, sizeof text) > 0 &&
              strcmp(text, "mic asr wire") == 0);
    probe("resources: no bit reads none",
          knot_res_text(0, text, sizeof text) == 4 &&
              strcmp(text, "none") == 0);

    knot_res_release("translate", all);
    knot_res_release("meeting", all);
    (void)app_settle("tui");
}


/* A short press of A is the ear on every page: the agent and the clock open
 * and close the voice chat, translate opens and confirms its own sentence, and
 * the meeting opens and pauses its take. A short press of B has one meaning per
 * page, and a turn or a sentence in flight is interrupted on the release. */
static void a_short_key_is_the_ear(void)
{
    knot_mic_view_t mic;
    int16_t quiet[KNOT_AUDIO_FRAME];

    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;

    /* The host has no microphone and no volume until the suite says so; the
     * press would otherwise be refused for the wrong reason. */
    knot_rec_set_root(g_root);
    knot_host_mic_attach(true);
    probe("the recorder prepares", knot_rec_prepare() == 0);

    (void)app_settle("tui");
    chat_press_once();

    /* A quiet room, frame by frame: the recorder makes the intention the view
     * reports true on its own pump. */
    memset(quiet, 0, sizeof quiet);

    for (unsigned i = 0; i < 8u; i++) {
        knot_host_mic_feed(quiet, KNOT_AUDIO_FRAME);
        for (unsigned j = 0; j < 4u && knot_host_mic_left() > 0; j++)
            knot_rec_pump();
    }

    probe("A short opens the chat", knot_chat_on());
    /* The key is the gate: a quiet room still opens the take at once, so the
     * microphone reports recording, not listening. */
    probe("the microphone is recording",
          knot_mic_view(&mic) && mic.state == KNOT_MIC_RECORDING);
    probe("the agent's lifecycle says on", knot_app_state("tui") == KNOT_APP_ON);
    probe("A short leaves the agent page up",
          strcmp(knot_app_name(), "tui") == 0);

    /* Leaving the agent closes the chat. The meeting page itself stays idle;
     * the folder is what takes the microphone, and it opens on a start. */
    probe("the meeting page opens over the chat", app_settle("meeting") == 0);
    probe("the page is idle", !knot_meeting_on());
    probe("the chat is closed as the agent page is left", !knot_chat_on());
    probe("a start takes the microphone", meeting_start() == 0);
    meeting_teardown();

    chat_press_once();
    probe("A short opens the chat again", knot_chat_on());

    chat_press_once();
    probe("the next press closes it", !knot_chat_on());

    /* B with nothing in flight never leaves the page; it is the mouth's switch.
     * The tests below assume the cable's setting, so put it back. */
    menu_tap();
    probe("B short leaves an idle agent alone",
          strcmp(knot_app_name(), "tui") == 0);
    knot_mouth_set(-1);

    /* A turn in flight is what B interrupts: the tap asks the loop to stop, and
     * the loop takes it at its next boundary. */
    knot_core.state = KNOT_STATE_ASSEMBLE;
    knot_core.has_question = true;
    menu_tap();
    knot_loop_advance();
    probe("B short cancels the turn",
          knot_core.state == KNOT_STATE_IDLE && !knot_core.has_question);

    /* Translate owns the microphone: A opens and confirms the ear there, and
     * B arms the spoken translation instead of interrupting. */
    probe("translate opens", app_settle("translate") == 0);
    chat_press_once();
    probe("A short opens the ear over translate", knot_translate_listening());
    knot_translate_hear("hello", 5, true);
    chat_press_once();
    knot_translate_poll();
    probe("A short confirms the sentence", knot_translate_rows() > 0);
    probe("A short does not open chat over translate", !knot_chat_on());
    probe("the ear is closed after the confirm", !knot_translate_listening());
    menu_tap();
    probe("B short keeps translate on", knot_translate_on());
    probe("B short toggles the speaker off", !knot_mouth_speak());
    probe("B short toggles it back on", knot_translate_say_toggle() &&
          knot_mouth_speak());
    probe("and leaves the translate page up",
          strcmp(knot_app_name(), "translate") == 0);

    /* The meeting page keeps the same semantic over its own sink: A opens the
     * take and the next A closes it into a pause, the folder staying put. */
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    probe("the meeting page opens for the ear test", app_settle("meeting") == 0);
    chat_press_once();
    knot_app_poll();
    probe("A short opens the meeting take", knot_meeting_on());
    chat_press_once();
    knot_app_poll();
    probe("A short closes it into a pause",
          !knot_meeting_on() && knot_meeting_paused());
    chat_press_once();
    knot_app_poll();
    probe("A short resumes the paused meeting", knot_meeting_on());
    meeting_teardown();

    (void)app_settle("tui");
    knot_host_mic_attach(false);
}

/* The agent's B key is the turn's interrupt while a turn is in flight, and the
 * mouth's switch when there is nothing to interrupt. The two meanings cannot
 * collide: the busy branch returns before the switch. */
static void agent_b_is_the_mouth_when_idle(void)
{
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;
    (void)app_settle("tui");

    knot_mouth_set(-1);
    if (!knot_mouth_speak())
        knot_mouth_set(1);
    probe("the agent starts with the mouth open", knot_mouth_speak());

    knot_app_key_b();
    probe("B short on an idle agent closes the mouth", !knot_mouth_speak());
    probe("B short opens no turn", !knot_core.has_question);

    knot_app_key_b();
    probe("B short opens the mouth again", knot_mouth_speak());
    probe("the agent page stays up", knot_app_is_agent());
}

/* The canvas page is cold until it is engaged. The A key is the person's
 * explicit signal to draw, so one press engages the voice and the first spoken
 * sentence opens a turn instead of being dropped as the room's noise. The chat
 * keeps the microphone with the page that already holds it, rather than
 * claiming it again under the agent's name. */
static void the_canvas_a_key_engages_a_cold_page(void)
{
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;

    knot_host_mic_attach(true);
    probe("the recorder prepares", knot_rec_prepare() == 0);

    probe("the canvas page is up", app_settle("canvas") == 0);
    probe("a cold canvas does not want voice yet", !knot_canvas_wants_voice());
    probe("the canvas page holds the microphone by being up",
          (knot_app_held("canvas") & (KNOT_RES_MIC | KNOT_RES_ASR)) ==
              (KNOT_RES_MIC | KNOT_RES_ASR));

    chat_press_once();
    probe("the A key engages the cold canvas", knot_canvas_wants_voice());
    /* The chat did not take the microphone under the agent's name: the canvas
     * keeps it, and the agent holds nothing. */
    probe("the chat leaves the microphone with the canvas",
          (knot_app_held("canvas") & (KNOT_RES_MIC | KNOT_RES_ASR)) ==
              (KNOT_RES_MIC | KNOT_RES_ASR) &&
          (knot_app_held("tui") & (KNOT_RES_MIC | KNOT_RES_ASR)) == 0);

    /* The next press is the confirm: it closes the chat and, because one
     * instruction is all a press buys, drops the engagement too. The next
     * instruction wants the A key again. */
    chat_press_once();
    probe("the next press closes the chat", !knot_chat_on());
    probe("the next press also drops the engagement",
          !knot_canvas_wants_voice());

    /* A fresh press re-engages the page for one more instruction. */
    chat_press_once();
    probe("the A key re-engages the page", knot_canvas_wants_voice());
    chat_press_once();
    probe("the confirm drops it again", !knot_chat_on() &&
          !knot_canvas_wants_voice());

    /* Leaving the page drops the engagement with it. */
    probe("the agent is back", app_settle("tui") == 0);
    probe("the agent page does not hold the canvas voice",
          !knot_canvas_wants_voice());

    knot_host_mic_attach(false);
}

/* The whiteboard's generalisation is the drawing language, not the three shapes
 * the page rules place. A picture no rule names - "画一个小猫" - opens the
 * canvas's own turn, the fixture answers with one `screen` draw that outlines
 * the figure from path/to/close strokes, and the script has to land on the
 * board. The page rules never reach the model; this one does, and it is the
 * proof that the model path can draw anything the language can outline. */
static void the_canvas_model_draws_a_shape_no_rule_names(void)
{
    char path[320];
    FILE *f;
    char stat[240];
    size_t ct = 0;

    knot_host_display_attach(true);
    (void)knot_view_start(NULL);
    knot_host_net_linked(true);
    knot_host_net_block(NULL);
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;

    probe("canvas model: the page is up", app_settle("canvas") == 0);
    probe("canvas model: the canvas is the page", knot_app_is_canvas());

    probe("canvas model: the turn knobs are set",
          knot_settings_set("llm.key", "k-1") == KNOT_SET_OK &&
          knot_settings_ready() == KNOT_READY_OK);
    knot_core.cfg.prompt_budget = KNOT_PROMPT_DEFAULT;
    knot_core.cfg.max_tool_rounds = KNOT_TOOL_ROUNDS;

    /* The table the turn reads is the one set immediately before it: entering
     * the page runs its own setup, and the app row is gated on the panel. The
     * count is read from the table before the call, never beside it: argument
     * evaluation order is not a place to rely on. */
    const knot_tool_t *canvas_tools = knot_canvas_tools(&ct);
    knot_tools_register_app(canvas_tools, ct);
    knot_tools_set_observed(KNOT_CAP_PANEL);
    char offered[KNOT_TOOLS_OFFER_MAX];
    size_t offered_n = knot_tools_render_named("screen", offered, sizeof offered);
    probe("canvas model: screen is offered",
          offered_n > 2 && strstr(offered, "\"screen\"") != NULL);

    /* The fixture answers with one screen draw: a closed four-point outline
     * built from path/to/close, the strokes a model uses for any figure. */
    snprintf(path, sizeof path, "%s/fixture.txt", g_root);
    f = fopen(path, "wb");
    probe("canvas model: the fixture opens", f != NULL);
    if (!f)
        return;

    fputs("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,"
          "\"id\":\"s1\",\"function\":{\"name\":\"screen\",\"arguments\":\""
          "{\\\"op\\\":\\\"draw\\\",\\\"script\\\":\\\"path 300,800 r; "
          "to 200,400; to 500,200; to 700,800; close\\\"}\"}}]}}]}\n\n", f);
    fputs("data: [DONE]\n\n---\n", f);
    fputs("data: {\"choices\":[{\"delta\":{\"content\":\"I outlined it\"}}]}\n\n", f);
    fputs("data: [DONE]\n\n", f);
    fclose(f);
    knot_host_net_reload();

    static const char question[] = "画一个小猫";
    const bool asked = knot_wire_ask_text(question, strlen(question));
    probe("canvas model: the sentence opens a turn",
          asked && knot_core.has_question);

    if (asked) {
        for (unsigned i = 0; i < 2000u &&
             (knot_core.has_question || knot_core.state != KNOT_STATE_IDLE); i++)
            knot_loop_advance();
    }

    knot_canvas_board_stat(0, 0, stat, sizeof stat);
    probe("canvas model: the outline reached the board",
          strstr(stat, "poly") != NULL);

    if (knot_core.has_question || knot_core.state != KNOT_STATE_IDLE) {
        knot_loop_cancel();
        knot_loop_advance();
    }
    (void)app_settle("tui");
}

/* The agenda's A-key chat runs its turn on the agent's path, so it still
 * claims the microphone under the agent's name - the canvas skip above must
 * not have swept it up. */
static void the_agenda_chat_still_claims_for_the_agent(void)
{
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;

    knot_host_mic_attach(true);
    probe("the recorder prepares", knot_rec_prepare() == 0);

    probe("the agenda page is up", app_settle("agenda") == 0);
    chat_press_once();
    probe("the agenda chat claims the microphone for the agent",
          (knot_app_held("tui") & (KNOT_RES_MIC | KNOT_RES_ASR)) ==
              (KNOT_RES_MIC | KNOT_RES_ASR));

    probe("the next press closes the chat", !knot_chat_toggle());
    probe("the agent is back", app_settle("tui") == 0);

    knot_host_mic_attach(false);
}
static bool answer_with(const char *word)
{
    char path[320];
    FILE *f;

    snprintf(path, sizeof path, "%s/fixture.txt", g_root);
    f = fopen(path, "wb");
    if (!f)
        return false;

    fprintf(f, "data: {\"choices\":[{\"delta\":{\"content\":\"%s\"}}]}\n\n", word);
    fputs("data: [DONE]\n\n", f);
    fclose(f);
    knot_host_net_reload();
    return true;
}

static void finish_reading(void)
{
    for (int i = 0; i < 200 && knot_wire_page_busy(); i++)
        knot_loop_advance();
}

/* A turn the reading left behind has not touched the wire yet: cancelling it
 * here drops the question before a request is posted. */
static void drop_turn(void)
{
    if (!knot_core.has_question && knot_core.state == KNOT_STATE_IDLE)
        return;

    knot_loop_cancel();
    knot_loop_advance();
}

/* The rules stay the fast path. A short sentence they do not know is one
 * reading, and the word that comes back is a mode the board already acts on.
 * A long sentence is a question and is not read. */
static void a_short_sentence_is_read(void)
{
    char script[160];
    char line[160];
    const char *ja = "会議を開いて";
    const char *drawn = "dessine un grand cercle rouge";
    const char *cat = "dessine un chat";
    const char *hour = "quelle heure est-il";
    const char *hello = "bonjour a tous";
    const char *longq =
        "please tell me everything you know about the weather today and tomorrow";
    size_t blen = 0;
    const char *body;
    size_t n;

    probe("a spoken clear is four characters once the period is gone",
          knot_page_span("清空白板。", strlen("清空白板。")) == 4);
    probe("a long sentence is past one command",
          knot_page_span(longq, strlen(longq)) > 48);
    probe("a big red circle is placed locally",
          knot_page_picture("circle", 'r', true, false, script, sizeof script) == 0 &&
          strcmp(script, "clear; paper w; circle 500,420 240 r") == 0);
    probe("a colour the board does not draw is refused",
          knot_page_picture("circle", 'q', false, false, script, sizeof script) != 0);

    knot_host_display_attach(true);
    (void)knot_view_start(NULL);
    knot_host_net_linked(true);
    knot_host_net_block(NULL);
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;
    probe("the agent page is up for a reading", app_settle("tui") == 0);
    probe("a key lets the reading start",
          knot_settings_set("llm.key", "k-1") == KNOT_SET_OK &&
          knot_settings_ready() == KNOT_READY_OK);

    knot_host_net_body_clear();
    probe("a sentence the rules know is not a reading",
          knot_wire_ask_text("清空", strlen("清空")) &&
          !knot_wire_page_busy() && !knot_core.has_question);
    body = knot_host_net_body(&blen);
    probe("and nothing was asked of the model", blen == 0 || body == NULL || body[0] == '\0');

    probe("the agent is back after the clear", app_settle("tui") == 0);

    knot_host_net_body_clear();
    probe("an english draw the rules already claim is not a reading",
          knot_wire_ask_text("draw a red circle", strlen("draw a red circle")) &&
          !knot_wire_page_busy());
    body = knot_host_net_body(&blen);
    probe("the rules did not ask the model either",
          blen == 0 || body == NULL || body[0] == '\0');
    knot_canvas_board_stat(0, 0, script, sizeof script);
    probe("the red circle is drawn from the words, no turn opened",
          knot_view_picture_front() && !knot_core.has_question &&
          strcmp(knot_app_name(), "canvas") == 0 &&
          strstr(script, "circle") != NULL);
    probe("the agent is back after the draw", app_settle("tui") == 0);

    knot_host_net_body_clear();
    probe("a long question is accepted at once",
          knot_wire_ask_text(longq, strlen(longq)) &&
          !knot_wire_page_busy() && knot_core.has_question);
    body = knot_host_net_body(&blen);
    probe("a long question is not read", blen == 0 || body == NULL || body[0] == '\0');
    drop_turn();

    probe("a stop answer is scripted", answer_with("translate"));
    probe("a sentence can be stopped while it is read",
          knot_wire_ask_text("abre la traduccion", strlen("abre la traduccion")) &&
          knot_wire_page_busy());
    knot_loop_cancel();
    probe("a stop drops the reading and leaves the agent",
          !knot_wire_page_busy() && !knot_core.has_question &&
          knot_core.state == KNOT_STATE_IDLE &&
          strcmp(knot_app_name(), "tui") == 0);

    probe("the meeting answer is scripted", answer_with("meeting"));
    knot_host_net_body_clear();
    probe("a japanese sentence is accepted",
          knot_wire_ask_text(ja, strlen(ja)));
    probe("and it is being read", knot_wire_page_busy());
    probe("it is not a turn yet", !knot_core.has_question);
    body = knot_host_net_body(&blen);
    probe("the reading carries the sentence",
          body && strstr(body, ja) != NULL);
    probe("the reading names the glass command",
          body && strstr(body, "glass command") != NULL);
    probe("the reading carries no tool table",
          body && strstr(body, "\"tools\"") == NULL);

    probe("a second sentence is refused while it is read",
          !knot_wire_ask_text("otra frase", strlen("otra frase")));
    knot_host_io_capture(true);
    knot_host_io_clear();
    n = knot_frame_encode(line, sizeof line, "ask", NULL, "t9", "hola amigo");
    knot_wire_feed(line, n);
    body = knot_host_io_captured(&blen);
    probe("the cable is told the board is busy",
          body && strstr(body, "\"t\":\"err\"") && strstr(body, "busy"));
    knot_host_io_capture(false);
    probe("the second sentence did not open a turn", !knot_core.has_question);

    finish_reading();
    probe("the reading finished", !knot_wire_page_busy());
    probe("the meeting page opened from the word",
          strcmp(knot_app_name(), "meeting") == 0 && !knot_core.has_question &&
          knot_core.state == KNOT_STATE_IDLE);
    probe("the agent is back", app_settle("tui") == 0);

    probe("the circle answer is scripted", answer_with("Circle R big"));
    probe("a french circle is accepted", knot_wire_ask_text(drawn, strlen(drawn)));
    finish_reading();
    knot_canvas_board_stat(0, 0, script, sizeof script);
    probe("the red circle is on the canvas app and no turn opened",
          !knot_wire_page_busy() && knot_view_picture_front() &&
          !knot_core.has_question && strcmp(knot_app_name(), "canvas") == 0 &&
          strstr(script, "circle") != NULL);
    probe("the agent is back for a reading", app_settle("tui") == 0);

    probe("the none answer is scripted", answer_with("none"));
    probe("a french question is accepted", knot_wire_ask_text(hour, strlen(hour)));
    finish_reading();
    probe("none leaves the sentence as a question",
          !knot_wire_page_busy() && knot_core.has_question &&
          strcmp(knot_app_name(), "tui") == 0);
    drop_turn();
    probe("that question is dropped",
          !knot_core.has_question && knot_core.state == KNOT_STATE_IDLE);

    probe("a prose answer is scripted", answer_with("not a command"));
    probe("a greeting is accepted", knot_wire_ask_text(hello, strlen(hello)));
    finish_reading();
    probe("prose leaves the sentence as a question",
          !knot_wire_page_busy() && knot_core.has_question);
    drop_turn();

    probe("the picture answer is scripted", answer_with("canvas ask"));
    probe("a french cat is accepted", knot_wire_ask_text(cat, strlen(cat)));
    finish_reading();
    probe("a picture with no shape stays a question on the canvas",
          !knot_wire_page_busy() && knot_view_picture_front() &&
          knot_core.has_question && strcmp(knot_app_name(), "canvas") == 0);
    drop_turn();

    (void)app_settle("tui");
}

/* The page treats an accepted ask as an open turn. A sentence the board
 * settles itself must close that turn, or the send button waits for a say
 * that will never come. */
static void a_settled_sentence_closes_the_page(void)
{
    static uint32_t storage[4u * (KNOT_LINE_MAX / 4u + 2u) + KNOT_LINE_MAX / 4u];
    char out[2048];
    uint32_t cursor = 0;
    bool lost = false;

    probe("the page ring starts", knot_web_init(storage, sizeof storage) >= 2);
    probe("the agent is up for the page", app_settle("tui") == 0);
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;

    probe("the page accepts 退出", knot_web_ask("退出", strlen("退出")));
    knot_web_poll();
    probe("退出 settled the glass and opened no turn",
          !knot_core.has_question && knot_core.state == KNOT_STATE_IDLE &&
          !knot_wire_page_busy());

    size_t n = knot_web_rows(0, out, sizeof out, &cursor, &lost);
    probe("the page is told the sentence was taken",
          n > 0 && strstr(out, "\"t\":\"ask\"") != NULL &&
          strstr(out, "退出") != NULL);
    probe("and told that nothing is left open",
          strstr(out, "idle") != NULL);
}

/* The agenda is passive on entry and declares only the panel. A may borrow the
 * ordinary chat; that invited turn is visible, interruptible and closed when
 * the page is left. */
static void agenda_is_a_passive_schedule_page(void)
{
    probe("agenda is a station", knot_app_owns("agenda"));
    probe("the clock is a view, not a station", !knot_app_owns("clock"));

    probe("the page enters it", app_settle("agenda") == 0);
    probe("the station is agenda", strcmp(knot_app_name(), "agenda") == 0);
    probe("the agent is not up", !knot_app_is_agent());
    probe("the page declares only the panel",
          knot_app_resources("agenda") == KNOT_RES_PANEL);
    probe("the page is on", knot_app_state("agenda") == KNOT_APP_ON);

    /* With nothing invited, B has no work to interrupt and opens no turn. */
    knot_app_key_b();
    probe("B leaves the page alone", strcmp(knot_app_name(), "agenda") == 0);
    probe("B opens no turn", !knot_core.has_question);

    knot_core.state = KNOT_STATE_ASSEMBLE;
    knot_core.has_question = true;
    probe("the invited turn makes the page busy",
          knot_app_state("agenda") == KNOT_APP_BUSY);
    knot_app_key_b();
    knot_loop_advance();
    probe("B interrupts a turn invited from the agenda",
          knot_core.state == KNOT_STATE_IDLE && !knot_core.has_question);

    /* Entry itself holds nothing and opens no turn; the beat keeps firing in
     * the background regardless. */
    probe("the page holds nothing", knot_app_held("agenda") == 0);
    probe("no turn opened", !knot_core.has_question);

    probe("the agent is back", app_settle("tui") == 0);
    probe("agenda is off after leaving", knot_app_state("agenda") == KNOT_APP_OFF);

    /* The page itself holds nothing, but A may borrow the ordinary chat. That
     * borrowed session must not follow the microphone into translate. */
    probe("agenda reopens for the chat check", app_settle("agenda") == 0);
    knot_host_mic_attach(true);
    probe("A's ordinary chat can start", knot_chat_set(true));
    probe("translate opens after agenda", app_settle("translate") == 0);
    probe("leaving agenda closed its chat", !knot_chat_on());
    (void)knot_chat_set(false);

    probe("agenda reopens for the turn check", app_settle("agenda") == 0);
    knot_core.state = KNOT_STATE_ASSEMBLE;
    knot_core.has_question = true;
    probe("translate opens with a turn invited", app_settle("translate") == 0);
    knot_loop_advance();
    probe("leaving agenda cancelled its invited turn",
          knot_core.state == KNOT_STATE_IDLE && !knot_core.has_question);
    (void)app_settle("tui");
}

/* A voice question on the agenda must reach the ordinary tool table. The
 * fixture answers with remind add, then a short confirmation; the schedule on
 * the volume, rather than the ASR note, is the proof that the turn ran. */
static void agenda_voice_can_add_a_reminder(void)
{
    char path[320];
    FILE *f;

    snprintf(path, sizeof path, "%s/fixture.txt", g_root);
    f = fopen(path, "wb");
    probe("agenda voice: the fixture opens", f != NULL);
    if (!f)
        return;

    fputs("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,"
          "\"id\":\"r1\",\"function\":{\"name\":\"remind\",\"arguments\":\""
          "{\\\"op\\\":\\\"add\\\",\\\"when\\\":\\\"+10m\\\","
          "\\\"text\\\":\\\"drink water\\\"}\"}}]}}]}\n\n", f);
    fputs("data: [DONE]\n\n---\n", f);
    fputs("data: {\"choices\":[{\"delta\":{\"content\":\"Reminder set\"}}]}\n\n", f);
    fputs("data: [DONE]\n\n", f);
    fclose(f);
    knot_host_net_reload();

    knot_tools_register_shared();
    probe("agenda voice: provisioning is ready",
          knot_settings_set("llm.key", "k-1") == KNOT_SET_OK);
    /* The app bench boots a page, not a turn, so the two turn knobs the loop
     * reads from the core config stay at zero unless the test fills them in. */
    knot_core.cfg.prompt_budget = KNOT_PROMPT_DEFAULT;
    knot_core.cfg.max_tool_rounds = KNOT_TOOL_ROUNDS;
    probe("agenda voice: the page opens", app_settle("agenda") == 0);

    /* Long enough to be a question rather than a page reading, so the ask
     * opens a turn straight into the tool table. */
    static const char question[] =
        "Please remind me to drink a glass of water about ten minutes from now";
    const bool asked = knot_wire_ask_text(question, strlen(question));

    probe("agenda voice: the question is accepted", asked);
    if (asked) {
        for (unsigned i = 0; i < 2000u &&
             (knot_core.has_question || knot_core.state != KNOT_STATE_IDLE); i++)
            knot_loop_advance();
    }

    probe("agenda voice: the reminder was written",
          file_has(KNOT_BEAT_FILE, "once ", "drink water"));
    probe("agenda voice: the beat sees the new row", knot_beat_count() == 1);

    drop_turn();
    (void)app_settle("tui");
    (void)answer_with("the room agreed");
}

/* A short voice command on the agenda goes through the page reading like the
 * agent's does, and the reading's "none" must open the turn: the agenda is a
 * turn-runner too, so its short command must not be dropped once the reading
 * decides it is a question rather than a page word. */
static void agenda_short_command_opens_a_turn(void)
{
    knot_host_display_attach(true);
    (void)knot_view_start(NULL);
    knot_host_net_linked(true);
    knot_host_net_block(NULL);
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_core.ready = true;

    probe("the agenda page is up for a reading", app_settle("agenda") == 0);
    probe("a key lets the reading start",
          knot_settings_set("llm.key", "k-1") == KNOT_SET_OK &&
          knot_settings_ready() == KNOT_READY_OK);

    probe("a none answer is scripted", answer_with("none"));
    probe("a short agenda command is accepted",
          knot_wire_ask_text("提醒我喝水", strlen("提醒我喝水")));
    probe("and it is being read", knot_wire_page_busy());
    probe("it is not a turn yet", !knot_core.has_question);
    finish_reading();
    probe("the reading leaves the short command as a question",
          !knot_wire_page_busy() && knot_core.has_question &&
          strcmp(knot_app_name(), "agenda") == 0);
    drop_turn();
    probe("that question is dropped",
          !knot_core.has_question && knot_core.state == KNOT_STATE_IDLE);
    (void)app_settle("tui");
}

/* The cable can ask which page is up and what each app holds, the same way it
 * asks the panel. Both are reads: `app` answers one row, `res` one row per app
 * closed by an empty row, so a host appends until the empty one and never has
 * to know how many apps there are. */
static void the_cable_reads_the_app_and_its_resources(void)
{
    char line[192];
    size_t n = 0;
    const char *out;

    knot_console_start(NULL, NULL, NULL, NULL, NULL, NULL, NULL);

    probe("the agent is up for the cable", app_settle("tui") == 0);

    knot_host_io_capture(true);
    knot_host_io_clear();

    n = knot_frame_encode(line, sizeof line, "app", NULL, NULL, "");
    knot_wire_feed(line, n);

    out = knot_host_io_captured(&n);
    probe("app: the cable reads the page and its state",
          out && strstr(out, "\"t\":\"app\"") != NULL &&
          strstr(out, "tui") != NULL);

    knot_host_io_clear();
    n = knot_frame_encode(line, sizeof line, "res", NULL, NULL, "");
    knot_wire_feed(line, n);

    out = knot_host_io_captured(&n);
    probe("res: the cable reads every app's hold",
          out && strstr(out, "\"t\":\"res\"") != NULL &&
          strstr(out, "tui holds") != NULL &&
          strstr(out, "canvas holds") != NULL &&
          strstr(out, "agenda holds") != NULL);

    knot_host_io_capture(false);
}

/* A page whose input is speech opens without a recogniser, says what is
 * missing, and refuses its input key. The page keeps its glass - a person can
 * still read the archive or the minutes - which is the difference between a
 * degraded page and a switch that bounced them back to the agent. */
static void a_missing_capability_opens_a_hint_page(void)
{
    probe("capability: asr.enable off is accepted",
          knot_settings_set("asr.enable", "off") == KNOT_SET_OK);

    probe("translate: the page opens", app_settle("translate") == 0);
    probe("translate: the page is up", strcmp(knot_app_name(), "translate") == 0);
    probe("translate: the page names the missing service",
          strstr(knot_app_why(), "ASR service") != NULL);
    probe("translate: the state is fault",
          knot_app_state("translate") == KNOT_APP_FAULT);
    probe("translate: the A key refuses", !knot_translate_input(true));

    probe("agent: the page still opens", app_settle("tui") == 0);
    probe("meeting: the page opens", app_settle("meeting") == 0);
    probe("meeting: the page names the missing service",
          strstr(knot_app_why(), "ASR service") != NULL);
    probe("meeting: a start is refused", knot_app_meeting_start() != 0);
    probe("agent: back to the agent", app_settle("tui") == 0);

    probe("capability: asr.enable on is accepted",
          knot_settings_set("asr.enable", "on") == KNOT_SET_OK);
    probe("translate: a later entry is not a fault",
          app_settle("translate") == 0 &&
          knot_app_state("translate") != KNOT_APP_FAULT);
    probe("agent: settle back", app_settle("tui") == 0);
}

int main(void)
{
    if (!boot() || !write_fixture()) {
        fprintf(stderr, "app: boot failed\n");
        return 1;
    }

    a_quiet_page_leaves_nothing();
    two_way_translate();
    meeting_is_the_page();
    a_tool_is_not_torn();
    a_key_waits_for_the_loop();
    a_key_can_leave();
    the_agent_policy_is_capped();
    a_menu_key_holds_to_switch();
    a_meeting_key_pauses();
    long_b_on_the_ended_page_starts_the_next();
    a_short_key_is_the_ear();
    agent_b_is_the_mouth_when_idle();
    the_canvas_a_key_engages_a_cold_page();
    the_canvas_model_draws_a_shape_no_rule_names();
    the_agenda_chat_still_claims_for_the_agent();
    a_state_language_is_one_line();
    a_declaration_is_a_reading();
    words_change_the_page();
    a_short_sentence_is_read();
    a_settled_sentence_closes_the_page();
    agenda_is_a_passive_schedule_page();
    agenda_voice_can_add_a_reminder();
    agenda_short_command_opens_a_turn();
    the_cable_reads_the_app_and_its_resources();
    a_failed_translation_frees_the_queue();
    translate_stop_keeps_the_page_usable();
    a_missing_capability_opens_a_hint_page();

    if (g_failures) {
        fprintf(stderr, "app: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("app: %u checks passed\n", g_checks);
    return 0;
}
