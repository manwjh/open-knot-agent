/* L0: the rows every board is offered, and the one a build chooses.
 *
 * The table is the board's contract with the model: a row it names is a call the
 * model may make, and a row that is half-written is a call that compiles and
 * fails at the worst moment. This suite holds the table's shape, and the one row
 * whose presence is a build decision rather than an observed capability - the
 * speech path's `voice`, absent when `KNOT_SPEECH` is off.
 *
 * It runs in both builds: `make check` on the real modules, `make check-absent`
 * on the absent backends. That is what closes the gap `doc/capabilities.md`
 * records - a promise about a missing row needs a test that builds the build the
 * promise is about. */

#include "knot/tool.h"
#include "knot_internal.h"
#include "canvas/screentool.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* The same default the table carries: a build that says nothing has the path. */
#ifndef KNOT_SPEECH
#define KNOT_SPEECH 1
#endif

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

static const knot_tool_t *g_rows;
static size_t g_count;

static bool has(const char *name)
{
    for (size_t i = 0; i < g_count; i++)
        if (strcmp(g_rows[i].name, name) == 0)
            return true;
    return false;
}

/* A name is what the model writes in a call, so it is one lowercase word: the
 * same shape `tools.c` matches, and the same shape a tool's own file is named. */
static bool wordy(const char *name)
{
    if (!name || name[0] < 'a' || name[0] > 'z')
        return false;

    for (const char *p = name; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9')))
            return false;

    return true;
}

static void the_table_is_whole(void)
{
    probe("rows: there is a table", g_rows != NULL && g_count > 0);

    if (!g_rows)
        return;

    bool whole = true;

    for (size_t i = 0; i < g_count; i++) {
        const knot_tool_t *row = &g_rows[i];

        if (!row->name || !row->name[0] ||
            !row->summary || !row->summary[0] ||
            !row->schema || row->schema[0] != '{' ||
            !row->start)
            whole = false;
    }

    probe("rows: every row has a name, a summary, a schema object and a start",
          whole);

    /* A capability bit the registry does not know is a row that can never be
     * offered: the mask is in `knot/tool.h` and this is where a sixth bit
     * arriving without its reader would show. */
    const uint8_t known = KNOT_CAP_NET | KNOT_CAP_CARD | KNOT_CAP_PANEL |
                          KNOT_CAP_MIC | KNOT_CAP_SPEAKER | KNOT_CAP_CAMERA;
    bool caps = true;

    for (size_t i = 0; i < g_count; i++)
        if (g_rows[i].caps & (uint8_t)~known)
            caps = false;

    probe("rows: no row names a capability the registry cannot observe", caps);
}

static void the_names_are_one_word_each(void)
{
    bool wordy_all = true;
    bool unique = true;

    for (size_t i = 0; i < g_count; i++) {
        if (!wordy(g_rows[i].name))
            wordy_all = false;

        for (size_t j = i + 1; j < g_count; j++)
            if (strcmp(g_rows[i].name, g_rows[j].name) == 0)
                unique = false;
    }

    probe("rows: every name is one lowercase word", wordy_all);
    probe("rows: no name appears twice", unique);
}

/* The rows whose presence is not a build option: the volume is where the journal
 * lives, the camera is filtered by capability at render time, and the Knot
 * station needs no device at all. */
static void the_rows_a_board_always_has(void)
{
    probe("rows: the volume is offered", has("fs"));
    probe("rows: the camera is offered (and filtered by capability)",
          has("look"));
    probe("rows: a station is offered", has("knot"));
    probe("rows: skills are offered", has("skill"));
    probe("rows: reminders are offered", has("remind"));
}

/* The drawing panel is not a shared row: the canvas app owns `screen` on its own
 * table, where the agent never offers it and the canvas page does. */
static void the_canvas_app_owns_screen(void)
{
    size_t ct = 0;
    const knot_tool_t *canvas = knot_canvas_tools(&ct);

    bool found = false;
    for (size_t i = 0; i < ct; i++)
        if (strcmp(canvas[i].name, "screen") == 0)
            found = true;

    probe("rows: the canvas app owns `screen`", ct == 1 && found);
    probe("rows: and it is gated on the panel capability",
          ct == 1 && canvas[0].caps == KNOT_CAP_PANEL);
}

/* The one row a build chooses. With the speech path off there is nothing behind
 * it - the absent backends answer "not here" - so offering it would be a tool
 * that can only fail. */
static void the_speech_row_follows_the_build(void)
{
    probe("rows: `voice` is offered exactly when the speech path is built",
          has("voice") == (KNOT_SPEECH != 0));
}

int main(void)
{
    g_rows = knot_rows_shared(&g_count);

    the_table_is_whole();
    the_names_are_one_word_each();
    the_rows_a_board_always_has();
    the_canvas_app_owns_screen();
    the_speech_row_follows_the_build();

    if (g_failures) {
        fprintf(stderr, "rows: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("rows: %u checks passed (%u rows, speech %s)\n", g_checks,
           (unsigned)g_count, KNOT_SPEECH ? "on" : "off");
    return 0;
}
