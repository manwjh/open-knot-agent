/* L0: the meeting page's status row.
 *
 * The main area is the words. The page's state and the channel that carries
 * them are the status row's: a meeting being open and a session hearing are two
 * different facts, and a page that showed only the first left "open and
 * listening" looking like "open and going nowhere". This holds the row to its
 * vocabulary and its budget; the words themselves are the meeting's own tests.
 *
 * The panel is driven directly - no task, no keys, no glass - and read back a
 * row at a time. The last row it reads is the status row. */

#include "asr/asr.h"

#include "knot/meeting.h"
#include "knot/settings.h"
#include "knot/store.h"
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

static void probe(const char *name, bool ok)
{
    g_checks++;

    if (ok)
        return;

    g_failures++;
    fprintf(stderr, "  %s\n", name);
}

/* 2026-11-12T10:30:00Z: a meeting's folder is named by the clock. */
#define T0 1794479400

static char g_root[256];

static void on_text(const char *text, size_t n, bool final, void *user)
{
    (void)text;
    (void)n;
    (void)final;
    (void)user;
}

static void on_end(int status, const char *note, void *user)
{
    (void)status;
    (void)note;
    (void)user;
}

static const knot_asr_sink_t SINK = { on_text, on_end, NULL };

static bool boot(void)
{
    snprintf(g_root, sizeof g_root, "/tmp/knot-view-meeting-XXXXXX");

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
    knot_host_display_attach(true);

    return knot_view_start(NULL) == 0;
}

/* The status row is the last row the panel has. Walking the dump is also how
 * the panel is counted, so a row that stopped being drawn would fail here
 * rather than read as a shorter row. A refused read clears the buffer, so the
 * row is read again by its number rather than kept from the walk. */
static int panel_rows(void)
{
    char line[SCREEN_MAX_COLS * 3 + 1];
    int n = 0;

    while (knot_view_row(line, sizeof line, n) >= 0 && n <= SCREEN_MAX_ROWS)
        n++;

    return n;
}

/* The page and the folder. The page comes up idle; opening is the start. */
static bool show_meeting(bool open)
{
    char said[160];
    size_t n = 0;

    if (knot_view_face_set("meeting") != 0)
        return false;
    if (!open)
        return !knot_meeting_on();
    if (knot_meeting_on())
        return true;
    return knot_meeting_open(said, sizeof said, &n);
}

static bool status_says(const char *text)
{
    char line[SCREEN_MAX_COLS * 3 + 1];
    const int rows = panel_rows();

    return rows > 0 &&
           knot_view_row(line, sizeof line, rows - 1) >= 0 &&
           strstr(line, text) != NULL;
}

/* The navigation row is the first row: the clock moved here from the status
 * row, so a reading for it is a reading of row zero. */
static bool nav_says(const char *text)
{
    char line[SCREEN_MAX_COLS * 3 + 1];

    return knot_view_row(line, sizeof line, 0) >= 0 &&
           strstr(line, text) != NULL;
}

static void the_status_row_names_the_channel(void)
{
    /* Entering the page leaves it idle. A start is what opens the folder. */
    probe("view: the meeting page opens idle", show_meeting(false));
    knot_view_present();
    probe("view: an idle meeting says IDLE",
          status_says("IDLE") && !status_says("ON"));

    probe("view: a start opens the meeting", show_meeting(true));
    knot_view_present();
    probe("view: an open meeting says ON", status_says("ON"));
    probe("view: the navigation row carries the clock", nav_says(":"));

    /* A session that has been opened but not yet polled is connecting: the one
     * moment the page can be up while the wire carries no words. */
    probe("view: a session opens", knot_asr_open(KNOT_ASR_PCM_STREAM, &SINK));
    knot_view_present();
    probe("view: a session still opening says CONNECT",
          status_says("CONNECT") && status_says("ON"));

    knot_asr_interrupt();
    for (unsigned i = 0; i < 8u && knot_asr_busy(); i++)
        knot_asr_poll();
    knot_view_present();
    probe("view: an ended session takes CONNECT away",
          !status_says("CONNECT") && status_says("ON"));

    /* Closing is the other way to stop taking words: the page becomes the
     * ended page, which says WRITING while the summary is still owed. */
    knot_meeting_close();
    knot_view_present();
    probe("view: a closed meeting still on the page says WRITING",
          status_says("WRITING") && !status_says("CONNECT"));
}

/* A live line longer than the glass used to be drawn past the end of the
 * page's copy. The newest words are what the main area keeps. */
static bool body_has(const char *text)
{
    char line[SCREEN_MAX_COLS * 3 + 1];
    const int rows = panel_rows();

    for (int i = 1; i + 1 < rows; i++) {
        if (knot_view_row(line, sizeof line, i) >= 0 && strstr(line, text) != NULL)
            return true;
    }

    return false;
}

static void a_long_line_keeps_its_end(void)
{
    char words[480];
    size_t n = 0;

    while (n + 12u <= sizeof words) {
        memcpy(words + n, "你好啊。", 12);
        n += 12u;
    }
    memcpy(words + n - 12u, "终稿在此", 12);

    probe("view: the meeting takes a socket",
          knot_settings_set("tools.base", "http://127.0.0.1") == KNOT_SET_OK);
    (void)knot_view_scale_set(2);
    probe("view: the meeting opens for a long line", show_meeting(true));
    knot_meeting_chunk(words, n);
    knot_view_present();
    probe("view: the main area keeps the end of a long line",
          body_has("终稿在此"));
    knot_meeting_close();
    knot_view_present();
    /* A stop leaves the ended page, not the minutes: the summary page takes
     * the body, and its title is what a closed meeting shows. */
    probe("view: a stopped meeting shows the ended page",
          body_has("MEETING ENDED"));
    probe("view: the stopped page says WRITING", status_says("WRITING"));
}

/* The window has more lines than the body can hold at the largest cell, so the
 * transcript reaches the top edge instead of sitting under a blank half. */
static void a_window_of_lines_fills_the_body(void)
{
    char line[SCREEN_MAX_COLS * 3 + 1];

    probe("view: a meeting opens for the fill test", show_meeting(true));
    probe("view: the fill test starts with an empty page",
          knot_meeting_rows() == 0);

    for (int i = 0; i < 10; i++) {
        char take[64];
        char words[32];

        snprintf(take, sizeof take, "/voice/rec/20261112/10301%d.wav", i % 10);
        snprintf(words, sizeof words, "第%d行文字。", i);
        (void)knot_meeting_keep(take, words, strlen(words), true);
    }

    knot_view_present();
    probe("view: ten lines are the whole window", knot_meeting_rows() == 10);
    probe("view: the first body row holds a line",
          knot_view_row(line, sizeof line, 1) >= 0 && line[0] != '\0');
    probe("view: a settled line opens with a two-cell indent",
          knot_view_row(line, sizeof line, 1) >= 0 &&
              line[0] == ' ' && line[1] == ' ');

    const int rows = panel_rows();

    probe("view: the live row is reserved when nothing is said",
          rows >= 4 && knot_view_row(line, sizeof line, rows - 2) >= 0 &&
              line[0] == '\0');
    probe("view: the minutes end above the reserved live row",
          rows >= 4 && knot_view_row(line, sizeof line, rows - 4) >= 0 &&
              line[0] != '\0');
}

/* The live row is the bottom strip, not a second paragraph: the minutes keep
 * the window above it and the draft is trimmed to the newest two lines. */
static void the_live_row_is_a_bottom_strip(void)
{
    char words[480];
    char line[SCREEN_MAX_COLS * 3 + 1];
    size_t n = 0;
    const int rows = panel_rows();

    while (n + 12u <= sizeof words) {
        memcpy(words + n, "你好啊。", 12);
        n += 12u;
    }
    memcpy(words + n - 12u, "终稿在此", 12);

    knot_meeting_chunk(words, n);
    knot_view_present();

    probe("view: the minutes keep the content window",
          knot_view_row(line, sizeof line, 1) >= 0 && line[0] != '\0');
    probe("view: the live tail is on the bottom body row",
          rows >= 3 && knot_view_row(line, sizeof line, rows - 2) >= 0 &&
              strstr(line, "终稿在此") != NULL);
    probe("view: the live row takes the two bottom lines",
          rows >= 4 && knot_view_row(line, sizeof line, rows - 3) >= 0 &&
              line[0] != '\0');
}

/* The same window at the cell the photo was taken at: a sentence of twenty-odd
 * characters takes two rows of thirty columns, so ten lines fill the eighteen
 * the body holds at one cell. */
static void a_window_of_lines_fills_a_one_cell_body(void)
{
    char line[SCREEN_MAX_COLS * 3 + 1];

    knot_meeting_close();
    (void)knot_view_scale_set(1);
    probe("view: a meeting opens at one cell", show_meeting(true));
    probe("view: the one-cell page starts empty", knot_meeting_rows() == 0);

    for (int i = 0; i < 10; i++) {
        char take[64];
        char words[64];

        snprintf(take, sizeof take, "/voice/rec/20261112/1030%02d.wav", i);
        snprintf(words, sizeof words, "第%d行文字，这一句写得长一些，好把内容区填满。", i);
        (void)knot_meeting_keep(take, words, strlen(words), true);
    }

    knot_view_present();
    probe("view: ten lines fill the one-cell body",
          knot_meeting_rows() == 10 &&
              knot_view_row(line, sizeof line, 1) >= 0 && line[0] != '\0');
}

int main(void)
{
    if (!boot()) {
        fprintf(stderr, "view meeting: the panel would not start\n");
        return 1;
    }

    the_status_row_names_the_channel();
    a_long_line_keeps_its_end();
    a_window_of_lines_fills_the_body();
    the_live_row_is_a_bottom_strip();
    a_window_of_lines_fills_a_one_cell_body();

    if (g_failures) {
        fprintf(stderr, "view meeting: %u of %u failed\n",
                g_failures, g_checks);
        return 1;
    }

    printf("view meeting: %u checks passed\n", g_checks);
    return 0;
}
