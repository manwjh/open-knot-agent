#include "face.h"

#include "knot/config.h"
#include "knot/knot.h"

#include <stdio.h>
#include <string.h>

/* The canvas face. The board in front of the panel is the page itself: the
 * main area is the picture's, drawn by `paint_canvas`, and this face owns the
 * body only in the one case the raster does not fit - a panel too narrow to
 * carry it - where it says so rather than leaving the text of the page before.
 * The status row is this face's, and it is what makes a person who switches to
 * the whiteboard see a page rather than the conversation wearing a picture. */

/* Only reached when the picture is not in front: clear the page before's text
 * and state why the glass is text rather than a drawing. */
static void draw(screen_t *s, const knot_view_status_t *status)
{
    static const char line[] = "canvas: this panel is too narrow";
    const int top = screen_main_top(s);
    const int bottom = screen_main_bottom(s);
    int r;

    (void)status;

    for (r = top; r <= bottom; r++)
        screen_clear_row(s, r, INK_PAPER);

    (void)view_place(s, top, bottom, line, sizeof line - 1u, INK_TEXT);
}

static void enter(screen_t *s)
{
    screen_zoom_foot(s, 1, 1, knot_view_scale());
}

/* The whiteboard's status row carries the turn, exactly as the agent page's
 * does: THINK while the model decides what to draw, EXEC while the screen tool
 * draws it, and the turn's clock right-aligned so a slow model reads as work
 * rather than a dead board. Idle is the page waiting for the next drawing.
 * The page's name lives in the navigation row, so it is not repeated here. */
static void status(screen_t *s, const knot_view_status_t *st)
{
    const bool working = knot_turn_busy();
    const char *word = knot_state() == KNOT_STATE_EXECUTE ? "EXEC" :
                       working ? "THINK" : "IDLE";
    screen_ink_t ink = strcmp(word, "IDLE") == 0 ? INK_DIM : INK_ACCENT;
    int at = 0;

    (void)st;
    at = view_status_next(s, at, view_status_text(s, at, word, ink));
    at = view_status_next(s, at, view_status_wire(s, at));

    if (working) {
        char t[16];
        const uint32_t ms = knot_turn_elapsed_ms();
        int n = snprintf(t, sizeof t, "%u.%us",
                         (unsigned)(ms / 1000u), (unsigned)((ms / 100u) % 10u));
        int cols = s->rows > 0 ? screen_cols(s, s->rows - 1) : 0;

        if (n > 0 && n < cols)
            (void)view_status_text(s, cols - n, t, INK_ACCENT);
    }
}

const view_face_t view_face_canvas = {
    .name = "canvas",
    .enter = enter,
    .draw = draw,
    .status = status,
};
