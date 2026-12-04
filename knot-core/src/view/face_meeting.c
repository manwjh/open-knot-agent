#include "face.h"

#include "knot/app.h"
#include "knot/config.h"
#include "asr/asr.h"
#include "knot/meeting.h"


#include <string.h>

/* The live row's fixed height: the sentence being recognized keeps the bottom
 * two lines, and the content window gets everything above them. */
#define MEET_LIVE_ROWS 2

/* The meeting page has two areas. The content window is the last part of the
 * minutes on the card: its newest line sits at the bottom of the window and
 * older lines climb above it, white. Each line opens with a two-cell indent, so
 * a dense block still shows where one line starts. The live row is the sentence
 * being recognized now: the bottom two lines, dim, trimmed to the newest words
 * so it never grows into the window. The two rows are reserved whether or not a
 * word has arrived yet, so the window does not move when a sentence starts or
 * settles. A settled sentence is written and moves into the window; the live
 * row clears for the next one.
 *
 * When a meeting ends, its place is taken by a page of its own: a title, the
 * summary the model wrote (or a placeholder while it is being written), and a
 * fixed hint at the bottom naming the gestures - A, or a long B - that start
 * the next meeting. Nothing is kept after the summary is shown. */

static void clear_body(screen_t *s, int row)
{
    const int bottom = screen_main_bottom(s);

    for (; row <= bottom; row++)
        screen_clear_row(s, row, INK_PAPER);
}

static int banner(screen_t *s, int row)
{
    const char *why = knot_app_why();
    int rows;
    int room;

    if (!why || !why[0] || row >= s->rows)
        return row;

    room = s->rows - row;
    rows = screen_rows(why, strlen(why), screen_cols(s, row));
    if (rows > 2)
        rows = 2;
    if (rows > room)
        rows = room;

    return row + screen_block(s, row, rows, why, strlen(why), INK_WARN);
}

/* The open line grows for the whole take. What does not fit is the older
 * part: the rows on the glass are the newest ones, so a word that just
 * arrived stays in the main area. */
static size_t live_tail(const char *text, size_t len, int cols, int rows)
{
    size_t at = 0;

    if (rows < 1 || cols < 1)
        return 0;

    while (at < len && screen_rows(text + at, len - at, cols) > rows) {
        size_t n = screen_fit_row(text + at, len - at, cols);

        if (n == 0)
            break;
        at += n;
    }

    return at;
}

/* The ended page: a meeting that has closed leaves its summary here, in place
 * of the minutes. One title line, the summary (or the placeholder while it is
 * still being written), and a fixed hint on the last body row naming the
 * gestures that start the next meeting once the summary has landed. */
static void draw_ended(screen_t *s, int body, int bottom)
{
    static const char hint[] = "A or hold B  next meeting";

    /* The hint owns the last body row, so the summary never runs under it. */
    if (bottom >= body)
        screen_block(s, bottom, 1, hint, sizeof hint - 1, INK_DIM);

    if (body >= bottom)
        return;

    static const char title[] = "MEETING ENDED";
    int row = body;

    row += screen_block(s, row, 1, title, sizeof title - 1, INK_ACCENT);

    if (row >= bottom)
        return;

    if (knot_meeting_summary_ready()) {
        char sum[1024];
        const size_t ln = knot_meeting_summary_text(sum, sizeof sum);

        if (ln > 0) {
            int room = bottom - row;
            int rows = screen_rows(sum, ln, screen_cols(s, row));

            if (rows > room)
                rows = room;
            if (rows > 0)
                (void)screen_block(s, row, rows, sum, ln, INK_TEXT);
        }
    } else {
        static const char writing[] = "writing the summary...";

        (void)screen_block(s, row, 1, writing, sizeof writing - 1, INK_DIM);
    }
}

static void draw(screen_t *s, const knot_view_status_t *status)
{
    /* Two leading cells indent every settled line; the live row uses the same
     * buffer without them. */
    char text[KNOT_ASR_LIVE_TEXT_MAX + 3u];
    int body = screen_main_top(s);
    int bottom;

    (void)status;

    body = banner(s, body);
    clear_body(s, body);

    bottom = screen_main_bottom(s);

    /* A closed meeting leaves its own page, in place of the minutes. */
    if (knot_meeting_ended()) {
        draw_ended(s, body, bottom);
        return;
    }

    /* The content window is the last part of the minutes on the card: its
     * newest line sits at the bottom of the window and older lines climb from
     * there. The live row is the sentence being recognised now; it keeps the
     * bottom two lines - the newest words of the draft - and never grows into
     * the window. When the sentence settles it is written and takes its place
     * at the bottom of the window. */
    if (bottom >= body) {
        /* The live row is two lines by the page's geometry, not by the length of
         * what is being said: a blank row where the next word will land is the
         * price of a window that never jumps under the reader. */
        const int cols = screen_cols(s, bottom);
        const int room = bottom - body + 1;
        const int rows = room < MEET_LIVE_ROWS ? room : MEET_LIVE_ROWS;
        const int top = bottom - rows + 1;
        const size_t ln = knot_meeting_live(text, sizeof text);

        if (ln > 0) {
            const size_t at = live_tail(text, ln, cols, rows);

            (void)view_place(s, top, bottom, text + at, ln - at, INK_DIM);
        }

        bottom = top - 1;
    }

    /* The content window: the newest minutes at its bottom, older lines above,
     * until the top of the body. It is the last part of the record, not the
     * whole of it; the card holds the rest. */
    for (int i = knot_meeting_rows() - 1; i >= 0 && bottom >= body; i--) {
        text[0] = ' ';
        text[1] = ' ';

        size_t ln = knot_meeting_row(i, text + 2, sizeof text - 2u);

        if (ln == 0)
            continue;

        /* The two spaces are the line's opening indent: the first row starts a
         * character in, its wrapped rows return to the margin. */
        bottom = view_place(s, body, bottom, text, ln + 2u, INK_TEXT);
    }
}

static void enter(screen_t *s)
{
    screen_zoom_foot(s, 1, 1, knot_view_scale());
}

/* The channel is the fact the page word cannot carry: a meeting being open and
 * a session carrying its words are two different things. A meeting says
 * `CONNECT` while its transcription socket is still opening - a start, a
 * reconnect - so an empty page is not mistaken for a room being heard. A
 * closing meeting has its own word, and its session is not the
 * question. */
static const char *channel(void)
{
    if (!knot_meeting_on() || knot_meeting_settling())
        return "";

    return knot_asr_phase() == KNOT_ASR_PHASE_CONNECT ? "CONNECT" : "";
}

/* The meeting's key facts: idle, open, paused, closing, or summarizing, and
 * whether the channel is carrying words. The page comes up idle; a start is
 * what opens the folder. The microphone and the clock are the navigation row's. */
static void status(screen_t *s, const knot_view_status_t *st)
{
    (void)st;

    const char *word;
    screen_ink_t ink;

    if (knot_meeting_summary_ready()) {
        word = "SUMMARY";
        ink = INK_ACCENT;
    } else if (knot_meeting_ended()) {
        word = "WRITING";
        ink = INK_ACCENT;
    } else if (knot_meeting_settling()) {
        word = "CLOSING";
        ink = INK_DIM;
    } else if (knot_meeting_on()) {
        word = "ON";
        ink = INK_ACCENT;
    } else if (knot_meeting_paused()) {
        word = "PAUSED";
        ink = INK_DIM;
    } else {
        word = "IDLE";
        ink = INK_DIM;
    }

    int at = 0;

    at = view_status_next(s, at, view_status_text(s, at, word, ink));
    (void)view_status_text(s, at, channel(), INK_ACCENT);
}

const view_face_t view_face_meeting = {
    .name = "meeting",
    .enter = enter,
    .draw = draw,
    .status = status,
};
