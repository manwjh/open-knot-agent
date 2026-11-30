#include "face.h"

#include "knot/knot.h"
#include "knot/state.h"
#include "knot/time.h"

#include <stdio.h>
#include <string.h>

/* The terminal face: one navigation row, one conversation in the main area, one
 * status row. The stream is the conversation - what the person asked and what
 * the agent answered - in the order it happened, newest at the bottom, and no way
 * back up: a thirty-column window is for talking, and the cable is where history
 * lives. The turn's process is not here; a single note takes the first body row
 * while it is current, and the logs belong to the cable and the web's module
 * page.
 *
 * The body says which words are settled in ink: a question is accent, a streamed
 * answer is dim until its `say` commits it to the ordinary answer text. Inside
 * a committed answer the sentence the speaker reads stays accent, so the glass
 * shows the same split the room hears: one sentence aloud, the rest for the
 * eye. */

/* Rows are what the screen scrolls, so a ring line wider than the row is one
 * line over two rows rather than half a line gone. At one cell that never
 * happens - the ring wraps to the width the panel has - and at two it is every
 * full line.
 *
 * The ring wraps at `g.win.cols`, which is the panel's one-cell width and never
 * narrower than two body rows, so a line here takes at most two rows. A line
 * that somehow took more is cut at the top edge rather than overwriting the bar:
 * the `from < top` clamp below is what keeps the bar's rows out of it. */
static void window(screen_t *s, int top, int height)
{
    int row = top + height - 1;     /* the row the newest line ends on */
    int cols;
    int row_px;

    if (height <= 0)
        return;

    cols = screen_cols(s, top);
    row_px = screen_px(s, top);

    for (size_t i = 0; row >= top; i++) {
        knot_view_row_t item;
        int lines, from;

        if (!knot_view_item(i, &item))
            break;

        /* A photograph is a row like a sentence, only taller: it scrolls with
         * the conversation and the words around it start below its last pixel
         * row. A picture whose pooled pixels are gone reads as its path, which
         * is a fact a reader can still use. */
        if (item.kind == 1) {
            if (!item.rgb) {
                screen_block(s, row, 1, item.text, strlen(item.text), INK_DIM);
                row--;
                continue;
            }

            lines = (item.h + row_px - 1) / row_px;
            if (lines < 1)
                lines = 1;

            from = row - lines + 1;

            int skip = 0;

            /* The top of a picture can be above the glass; what is left starts
             * part-way down the pixels, not at their first line. */
            if (from < top) {
                skip = top - from;
                from = top;
            }

            screen_photo(s, from, row - from + 1, item.id, skip * row_px,
                         row_px);
            row -= lines;
            continue;
        }

        lines = screen_rows(item.text, strlen(item.text), cols);
        from = row - lines + 1;

        /* A line older than the top edge keeps the beginning of itself, which is
         * where a reader arrives from. */
        if (from < top)
            from = top;

        screen_block_marked(s, from, row - from + 1, item.text,
                            strlen(item.text), (screen_ink_t)item.ink,
                            item.say_from, item.say_to, SCREEN_INK_SAY);
        row -= lines;
    }

    /* What the ring did not reach is paper. A ring shorter than the body leaves
     * the rows above its oldest line untouched, and a row nothing draws is a row
     * that keeps whatever used to be on it. */
    for (; row >= top; row--)
        screen_clear_row(s, row, INK_PAPER);
}

/* What the turn is doing, once a second and a tenth is what makes a slow model
 * read as work rather than as a dead board. The status row has the word; this is
 * the line under it with the phase and the clock. It goes away the moment the
 * first fragment arrives, because then the answer is the news. */
static const char *activity_line(char *buf, size_t cap)
{
    if (!knot_turn_busy() || knot_view_streamed())
        return NULL;

    const char *phase = "THINKING";

    switch (knot_state()) {
    case KNOT_STATE_ASSEMBLE: phase = "ASSEMBLING"; break;
    case KNOT_STATE_REQUEST:  phase = "REQUESTING"; break;
    case KNOT_STATE_STREAMING: phase = "RECEIVING"; break;
    case KNOT_STATE_DECIDE:   phase = "DECIDING"; break;
    case KNOT_STATE_EXECUTE:  phase = "TOOL"; break;
    case KNOT_STATE_COMMIT:   phase = "COMMITTING"; break;
    default: break;
    }

    static const char *const DOTS[] = { ".", "..", "..." };
    const uint32_t ms = knot_turn_elapsed_ms();
    unsigned dot = (unsigned)((ms / 300u) % 3u);

    /* The clock is the status row's now: the body says what the turn is doing,
     * and the status row says how long it has been at it. One place per fact. */
    snprintf(buf, cap, "%s%s", phase, DOTS[dot]);
    return buf;
}

/* The open sentence grows for as long as the person is talking. One gray row
 * holds the newest words; the older part is what scrolls out of it. */
static size_t note_tail(const char *text, size_t len, int cols, int rows)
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

static void view_terminal_draw(screen_t *s, const knot_view_status_t *status)
{
    char act_buf[48];
    int top = screen_main_top(s);
    int bottom = screen_main_bottom(s);

    /* The agent page is the conversation and nothing else: the provision hint
     * belongs to the boot picture, and a person who is talking is not reading
     * how to set a password. The status row still carries the wire. */

    /* The process zone: one fixed row at the bottom of the body. Every fact the
     * board states while nothing is committed lives here and nowhere else - a
     * refusal (the reason a press did nothing), the sentence being recognised,
     * a wait note or a failure that has not ended the turn, and the turn's
     * phase. They never overlap in time, and a refusal wins the row: it is the
     * one thing a person cannot see anywhere else. */
    if (top <= bottom) {
        knot_state_view_t board;
        knot_state_read(&board);
        const char *proc = board.refused ? board.why : view_note_line();
        const bool strong = board.refused ? true : view_note_strong();
        const bool live = board.refused ? false : view_note_live();
        int zone = bottom - top + 1;

        if (zone > 1)
            zone = 1;

        if (!proc && !board.refused)
            proc = activity_line(act_buf, sizeof act_buf);

        /* The whole zone is cleared, so a process that shrank or ended leaves
         * paper, not last frame's words. */
        for (int r = bottom - zone + 1; r <= bottom; r++)
            screen_clear_row(s, r, INK_PAPER);

        if (proc && proc[0]) {
            size_t len = strlen(proc);
            int cols = screen_cols(s, bottom);
            size_t at = live ? note_tail(proc, len, cols, zone) : 0;
            int rows = screen_rows(proc + at, len - at, cols);

            if (rows > zone)
                rows = zone;
            if (rows > 0) {
                int from = bottom - rows + 1;

                screen_block(s, from, rows, proc + at, len - at,
                             strong ? INK_TEXT : INK_DIM);
            }
        }

        bottom -= zone;
    }

    if (top <= bottom)
        window(s, top, bottom - top + 1);
}

/* The body's cell is a setting of this face rather than a face of its own: the
 * geometry is restated here every time the terminal comes up, so a new cell
 * reaches the glass by asking for another entrance. */
static void enter(screen_t *s)
{
    screen_zoom_foot(s, 1, 1, knot_view_scale());
}

/* The agent's key facts: what the turn is doing, and the wire. The microphone
 * and the clock are board facts; the navigation row keeps them whether this
 * page is up or not. Heap and log level are diagnostics, and diagnostics have
 * their own page now. */
static void status(screen_t *s, const knot_view_status_t *st)
{
    /* The one state a person reads, composed once in `knot/state.h`. The row
     * says the foreground work; the ear and the mouth are the navigation row's
     * two pictograms, so this page keeps no word for either. */
    knot_state_view_t board;
    knot_state_read(&board);
    const bool in_turn = board.work == KNOT_WORK_THINK || board.work == KNOT_WORK_EXEC;
    const bool working = board.work != KNOT_WORK_IDLE;
    const screen_ink_t ink = working ? INK_ACCENT : INK_DIM;
    int at = 0;

    (void)st;
    at = view_status_next(s, at, view_status_text(s, at, knot_work_name(board.work), ink));
    at = view_status_next(s, at, view_status_wire(s, at));

    /* The turn's clock, right-aligned where the picture's `PIC` used to sit.
     * It is the one number that says the board is still working, and it is
     * always in this fixed spot while a turn runs, whatever the body's process
     * zone is showing. */
    if (in_turn) {
        char t[16];
        const uint32_t ms = board.elapsed_ms;
        int n = snprintf(t, sizeof t, "%u.%us",
                         (unsigned)(ms / 1000u), (unsigned)((ms / 100u) % 10u));
        int cols = s->rows > 0 ? screen_cols(s, s->rows - 1) : 0;

        if (n > 0 && n < cols)
            (void)view_status_text(s, cols - n, t, INK_ACCENT);
    }
}

const view_face_t view_face_tui = {
    .name = "tui",
    .enter = enter,
    .draw = view_terminal_draw,
    .status = status,
};
