/* L0: the two-way interpreter's face at both reading sizes.
 *
 * Two zones - A above, B below - with one band between them that names both
 * languages, and the current exchange, live sentence and session count are read
 * back from the real panel grid. At the large cell the current exchange wins
 * over history; at the small cell the earlier exchange remains readable. */

#include "knot/app.h"
#include "knot/audio.h"
#include "knot/log.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/transform.h"
#include "knot/translate.h"
#include "knot/view.h"

#include "view/screen.h"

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

static bool boot(void)
{
    snprintf(g_root, sizeof g_root, "/tmp/knot-view-translate-XXXXXX");

    if (!mkdtemp(g_root))
        return false;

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

    knot_host_display_attach(true);
    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;
    knot_core.cfg.url = "http://127.0.0.1/llm";
    knot_core.cfg.auth = "";
    knot_core.cfg.model = "m-test";

    return knot_view_start(NULL) == 0;
}

static bool write_fixture(void)
{
    char path[320];
    FILE *f;

    snprintf(path, sizeof path, "%s/fixture.txt", g_root);
    f = fopen(path, "wb");

    if (!f)
        return false;

    fputs("data: {\"choices\":[{\"delta\":{\"content\":\"The room agreed\"}}]}\n\n", f);
    fputs("data: [DONE]\n\n", f);
    fclose(f);
    return setenv("KNOT_FIXTURE", path, 1) == 0;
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

/* The row that carries `text`, or -1. A language label is found by its `↑` or
 * `↓` arrow, so the badge can be read off the same cell the label begins in. */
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

static void present(void)
{
    knot_view_present();
    knot_view_present();
}

static void finish_latest(void)
{
    for (unsigned i = 0; i < 2000u; i++) {
        char dst[96] = "";
        const int latest = knot_translate_rows() - 1;

        knot_translate_poll();
        if (knot_transform_busy())
            knot_transform_poll();
        knot_translate_poll();

        if (latest >= 0 &&
            knot_translate_row(latest, NULL, 0, dst, sizeof dst) > 0 && dst[0])
            return;
    }
}

/* A fresh page names the person's own language - the `owner.lang` setting,
 * Chinese out of the box - and defaults the other side to English, so a talk in
 * the person's language translates at once. One language to configure, not two. */
static void the_default_language_is_the_persons(void)
{
    knot_translate_start();
    knot_view_face("translate");
    present();
    probe("A is the person's language by default",
          page_has("\xe2\x86\x91 Chinese"));
    probe("B defaults to English", page_has("\xe2\x86\x93 English"));
    knot_translate_stop();
}

/* The side carrying the conversation wears the badge - the mark's paper under
 * white text - while the quiet side keeps the dim header. Before anyone speaks
 * it is the person's own side, A. */
static void the_active_side_wears_the_badge(void)
{
    int a_row;
    int b_row;

    knot_translate_stop();
    knot_translate_start();
    knot_view_face("translate");
    probe("the two languages are named for the badge",
          knot_translate_lang_own_set("English") &&
          knot_translate_lang_other_set("Chinese"));
    knot_view_present();

    a_row = row_with("\xe2\x86\x91");
    b_row = row_with("\xe2\x86\x93");
    probe("the two languages share the band",
          a_row >= 0 && b_row >= 0 && a_row == b_row);
    probe("A wears the badge before anyone speaks",
          knot_view_cell_ink(a_row, 0) == INK_BADGE);

    knot_translate_stop();
}

static void the_two_zones_name_their_languages(void)
{
    probe("translate opens", knot_view_face_set("translate") == 0);
    probe("the person's language is named",
          knot_translate_lang_own_set("English"));
    probe("the other language is named",
          knot_translate_lang_other_set("Chinese"));
    present();
    probe("the A zone names its language", page_has("\xe2\x86\x91 English"));
    probe("the B zone names its language", page_has("\xe2\x86\x93 Chinese"));
    const int band = row_with("\xe2\x86\x91 English");

    probe("the A key opens the ear", knot_translate_input(true));
    knot_translate_hear("the ", 4, false);
    knot_translate_hear("the room", 8, false);
    present();
    probe("live recognition is visible", page_has("the room"));
    probe("an uncertain live sentence starts in B",
          row_with("the room") > row_with("\xe2\x86\x93 Chinese"));
    probe("live recognition does not move the divider",
          row_with("\xe2\x86\x91 English") == band);

    static const char long_live[] =
        "alpha bravo charlie delta echo foxtrot golf hotel india juliet kilo "
        "lima mama november oscar papa quebec romeo sierra tango uniform "
        "victor whiskey xray yankee zulu";

    knot_translate_hear(long_live, sizeof long_live - 1u, false);
    present();
    probe("live keeps the newest words", page_has("yankee"));
    probe("live drops words beyond its two rows", !page_has("alpha bravo"));
    probe("a long live sentence still cannot move the divider",
          row_with("\xe2\x86\x91 English") == band);

    knot_translate_hear("the room agreed", 15, true);
    probe("the A key confirms the sentence", knot_translate_input(false));
    knot_translate_poll();
    present();
    probe("a sentence in flight says so", page_has("Translating..."));

    finish_latest();
    present();
    probe("the answer is on the glass", page_has("The room agreed"));
    probe("the source stays in its own zone",
          row_with("the room agreed") < row_with("\xe2\x86\x91"));
    probe("the answer lands in the other zone",
          row_with("The room agreed") > row_with("\xe2\x86\x93"));
    probe("the session count is on the status row", page_has("1 LINE"));
}

static void large_type_keeps_the_present(void)
{
    (void)knot_translate_input(true);
    knot_translate_hear("a second sentence", 18, true);
    (void)knot_translate_input(false);
    finish_latest();
    present();
    probe("small type keeps earlier history", page_has("the room agreed") &&
          page_has("a second sentence"));

    /* The cell is a panel setting, not a page: changing it here keeps the
     * session the page has already counted. */
    (void)knot_view_scale_set(2);
    probe("large type opens translate", knot_view_face_set("translate") == 0);
    (void)knot_translate_input(true);
    knot_translate_hear("the current sentence", 20, true);
    (void)knot_translate_input(false);
    finish_latest();
    present();

    probe("large type shows the current exchange", page_has("the current sentence"));
    /* Each zone now holds one language, so the body keeps one more line than it
     * did when a zone stacked a source and its answer together: the newest two
     * sentences stay, and only the oldest scrolls out. */
    probe("large type drops the oldest history", !page_has("the room agreed"));
    probe("the status still counts the session", page_has("3 LINES"));
}

/* A sentence typed into the page's text channel is a row like a heard one:
 * the glass keeps the sentence and its translation, and the row's channel is
 * what decides the ink it is drawn in. */
static void a_typed_sentence_joins_the_chat(void)
{
    probe("a typed sentence is taken", knot_translate_type("bonjour", 7));
    knot_translate_poll();
    present();
    probe("the typed sentence is on the glass", page_has("bonjour"));
    probe("it waits for its translation", page_has("Translating..."));

    finish_latest();
    present();
    probe("the typed sentence is translated", page_has("The room agreed"));
    probe("the status counts it", page_has("4 LINES"));
}

/* The other language defaults to English, so a sentence in the person's own
 * language translates at once instead of waiting for a second speaker. */
static void the_other_language_defaults_to_english(void)
{
    char dst[64];

    /* Earlier tests left the own language at English; restore the person's
     * Chinese so the default other language is the one this checks. */
    (void)knot_translate_lang_own_set("Chinese");
    knot_translate_start();
    knot_view_face("translate");

    probe("default: the other language is English",
          strcmp(knot_translate_lang_other(), "English") == 0);

    probe("default: the ear opens", knot_translate_input(true));
    knot_translate_hear("你吃饭了吗", strlen("你吃饭了吗"), true);
    probe("default: the key confirms", knot_translate_input(false));
    finish_latest();

    dst[0] = '\0';
    (void)knot_translate_row(0, NULL, 0, dst, sizeof dst);
    probe("default: the sentence translates at once",
          strcmp(dst, "The room agreed") == 0);

    knot_translate_stop();
}

/* A record survives a leave and a re-entry: the fixed state file carries the
 * language pair and the transcript, so the page resumes instead of starting
 * blank. The B long press (`knot_translate_clear`) archives then empties it,
 * so the next entry has nothing to resume. */
static void a_record_resumes_and_clears(void)
{
    char src[64];
    char dst[64];

    knot_translate_start();
    (void)knot_translate_lang_own_set("English");
    (void)knot_translate_lang_other_set("French");
    probe("record: the ear opens", knot_translate_input(true));
    knot_translate_hear("bonjour encore", 14, true);
    probe("record: the key confirms", knot_translate_input(false));
    finish_latest();
    knot_translate_stop();

    /* A fresh entry is blank until it resumes. */
    knot_translate_start();
    probe("record: a fresh entry is blank", knot_translate_rows() == 0);

    knot_translate_resume();
    probe("record: resume restores the row", knot_translate_rows() == 1);
    probe("record: resume restores the language pair",
          strcmp(knot_translate_lang_own(), "English") == 0 &&
          strcmp(knot_translate_lang_other(), "French") == 0);

    src[0] = '\0';
    dst[0] = '\0';
    (void)knot_translate_row(0, src, sizeof src, dst, sizeof dst);
    probe("record: resume restores the pair",
          strcmp(src, "bonjour encore") == 0 &&
          strcmp(dst, "The room agreed") == 0);

    /* The B long press archives and empties the record. */
    knot_translate_clear();
    probe("record: clear empties the transcript", knot_translate_rows() == 0);
    probe("record: the page stays on", knot_translate_on());

    /* Nothing is left to resume afterwards. */
    knot_translate_stop();
    knot_translate_start();
    knot_translate_resume();
    probe("record: nothing resumes after a clear", knot_translate_rows() == 0);

    knot_translate_stop();
}

int main(void)
{
    if (!boot() || !write_fixture()) {
        fprintf(stderr, "view translate: boot failed\n");
        return 1;
    }

    the_default_language_is_the_persons();
    the_active_side_wears_the_badge();
    the_two_zones_name_their_languages();
    large_type_keeps_the_present();
    a_typed_sentence_joins_the_chat();
    the_other_language_defaults_to_english();
    a_record_resumes_and_clears();

    if (g_failures) {
        fprintf(stderr, "view translate: %u of %u failed\n",
                g_failures, g_checks);
        return 1;
    }

    printf("view translate: %u checks passed\n", g_checks);
    return 0;
}
