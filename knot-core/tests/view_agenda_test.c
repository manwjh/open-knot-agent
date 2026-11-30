/* L0: the agenda's clock, schedule and invited voice input on the real grid. */

#include "knot/app.h"
#include "knot/audio.h"
#include "knot/beat.h"
#include "knot/log.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/view.h"

#include "view/screen.h"
#include "voice/chat.h"

#include "knot_internal.h"
#include "host.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NOW 1793840400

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
    snprintf(g_root, sizeof g_root, "/tmp/knot-view-agenda-XXXXXX");

    if (!mkdtemp(g_root))
        return false;

    knot_host_set_root(g_root);
    knot_host_mic_attach(true);
    knot_rec_set_root(g_root);
    knot_host_clock_none(false);
    knot_host_clock_set(NOW);

    knot_store_t *flash = knot_store_open();

    if (!flash || knot_log_init(flash) != 0)
        return false;
    if (knot_settings_open(knot_host_kv()) != 0)
        return false;
    if (knot_rec_prepare() != 0)
        return false;
    if (knot_settings_set("time.utc_offset", "+08:00") != KNOT_SET_OK)
        return false;

    knot_host_display_attach(true);
    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;

    return knot_view_start(NULL) == 0;
}

static bool schedule(const char *text)
{
    return knot_file_write(KNOT_BEAT_FILE, text, strlen(text)) == (long)strlen(text) &&
           knot_beat_reload() >= 0;
}

static void present(void)
{
    knot_view_present();
    knot_view_present();
}

static bool page_has(const char *text)
{
    char line[SCREEN_MAX_COLS * 3 + 1];

    for (int row = 0; row <= SCREEN_MAX_ROWS; row++) {
        if (knot_view_row(line, sizeof line, row) < 0)
            break;
        if (strstr(line, text))
            return true;
    }
    return false;
}

static int row_with(const char *text)
{
    char line[SCREEN_MAX_COLS * 3 + 1];

    for (int row = 0; row <= SCREEN_MAX_ROWS; row++) {
        if (knot_view_row(line, sizeof line, row) < 0)
            break;
        if (strstr(line, text))
            return row;
    }
    return -1;
}

static void the_clock_schedule_and_voice_share_one_fixed_page(void)
{
    probe("the schedule is accepted",
          schedule("daily 10:00 voice {\"text\":\"later\"}\n"
                   "daily 09:30 voice {\"text\":\"first\"}\n"));
    probe("agenda opens", knot_view_face_set("agenda") == 0);
    present();

    probe("the date and weekday are visible", page_has("2026-11-05 Thu"));
    probe("the nearest reminder is first",
          row_with("09:30  first") >= 0 &&
          row_with("09:30  first") < row_with("10:00  later"));
    probe("the status names the next reminder",
          page_has("NEXT") && page_has("09:30"));

    probe("A opens the ordinary chat", knot_chat_set(true));
    present();
    probe("listening has an immediate status", page_has("LISTEN NEXT"));
    probe("listening has an immediate body hint", page_has("Listening..."));

    knot_view_hear("hello", 5);
    present();
    const int live_row = row_with("hello");

    probe("the heard draft is visible", live_row >= 0);

    static const char long_live[] =
        "alpha bravo charlie delta echo foxtrot golf hotel india juliet kilo "
        "lima mama november oscar papa quebec romeo sierra tango uniform "
        "victor whiskey xray yankee zulu";

    knot_view_hear(long_live, sizeof long_live - 1u);
    present();
    probe("live keeps the newest words", page_has("zulu"));
    probe("live discards words beyond its one row", !page_has("alpha bravo"));
    probe("live never moves its reserved row", row_with("zulu") == live_row);

    (void)knot_chat_set(false);
    knot_view_hear(NULL, 0);
    knot_core.state = KNOT_STATE_ASSEMBLE;
    knot_core.has_question = true;
    present();
    probe("an invited turn says busy", page_has("BUSY"));
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
}

static void empty_states_say_what_is_actually_missing(void)
{
    knot_host_clock_none(true);
    present();
    probe("a schedule without a clock waits for a fix", page_has("waiting for clock"));
    probe("it is not called an empty schedule", !page_has("no schedule"));

    probe("an empty schedule is accepted", schedule(""));
    present();
    probe("an actually empty schedule says so", page_has("no schedule"));

    probe("a bad schedule row is refused", schedule("hourly 5 voice\n"));
    present();
    probe("a parse failure is not shown as no schedule", page_has("schedule error"));

    knot_host_clock_none(false);
    knot_host_clock_set(NOW);
}

int main(void)
{
    if (!boot()) {
        fprintf(stderr, "view agenda: boot failed\n");
        return 1;
    }

    the_clock_schedule_and_voice_share_one_fixed_page();
    empty_states_say_what_is_actually_missing();

    if (g_failures) {
        fprintf(stderr, "view agenda: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("view agenda: %u checks passed\n", g_checks);
    return 0;
}
