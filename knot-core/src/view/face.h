#ifndef KNOT_VIEW_FACE_H
#define KNOT_VIEW_FACE_H

#include <stdbool.h>
#include <stdint.h>

#include "knot/face.h"
#include "knot/view.h"
#include "screen.h"

/* The setup face is a build option of its own: a board without the DRAM for
 * another 200-byte face it never opens leaves it out, and a board whose only
 * display is the cable does not need one at all. The build defines this from
 * `KNOT_VIEW_SETUP`; a suite that compiles the view defines it too, because the
 * face is what it tests. */
#ifndef KNOT_FACE_SETUP
#define KNOT_FACE_SETUP 0
#endif

/* The internal name for the public face type. The face's shape is the public
 * contract (`knot/face.h`, a screen the view defines and a board never opens);
 * this alias keeps the view's own files saying what they have always said while
 * a board registers the same shape through the public header. */
typedef knot_face_t view_face_t;

extern const view_face_t view_face_tui;
extern const view_face_t view_face_translate;
extern const view_face_t view_face_meeting;
extern const view_face_t view_face_canvas;
extern const view_face_t view_face_agenda;
#if KNOT_FACE_SETUP
extern const view_face_t view_face_setup;
#endif
extern const view_face_t view_face_settings;
extern const view_face_t view_face_usb;
extern const view_face_t view_face_ble;
extern const view_face_t view_face_pairing;
extern const view_face_t view_face_allow;

/* The access gate's card, wired to the A and B keys in the view's key routing. */
void view_gate_answer(bool allow);

/* Every face the table holds, in the order the keys walk them. The canvas is a
 * face now: the whiteboard is its own app and its own page, and the picture in
 * front of the panel is that page rather than a layer over the conversation.
 * The agenda follows the canvas: one app that reads the hour and the schedule
 * as a page, four views walked by B. The settings card, the USB card and the
 * pairing card are the last faces: each is a door, not an app, and they sit
 * after the setup card so the setup face's own index stays put. */
#define VIEW_FACE_COUNT (10 + (KNOT_FACE_SETUP ? 1 : 0))

/* The terminal's body - the bar, the next cable step, and the ring under them.
 * The cell it is drawn at is the terminal's own setting, read when the face
 * enters. */

/* What a face reads. `from_newest` counts back from the last row written, so 0
 * is the newest; a row is what the screen scrolls, never a part of one. */
size_t knot_view_count(void);
const char *knot_view_line(size_t from_newest, uint8_t *ink);

/* The status row's helpers: each draws at the last row, if it fits, and answers
 * the cells used (0 when it did not). The page decides the order and what to
 * drop; the helpers do not choose a priority. */
int view_status_text(screen_t *s, int at, const char *text, screen_ink_t ink);
int view_status_next(const screen_t *s, int at, int used);
int view_status_wire(screen_t *s, int at);

/* The board's own voice while a turn has nothing to show yet: the wait note or
 * the sentence for a failure that has not ended the turn, or NULL. It is drawn
 * in the body's first row and cleared when the conversation moves. */
const char *view_note_line(void);

/* True while the note is the sentence being recognised, so a face can keep
 * the newest words when two rows are not enough. */
bool view_note_live(void);

/* True while the note is the greeting rather than a process line. */
bool view_note_strong(void);

/* The row's band. The presenter calls it before the face's status. */
void view_status_band(screen_t *s);

/* A block laid upward from `bottom`, the way the terminal lays a line. The value
 * returned is the row above what was drawn. A block taller than the room keeps
 * its beginning and stops at `top`. */
static inline int view_place(screen_t *s, int top, int bottom, const char *text,
                             size_t len, screen_ink_t ink)
{
    int lines;
    int from;

    if (!s || bottom < top || !text || len == 0)
        return bottom;

    lines = screen_rows(text, len, screen_cols(s, top));
    if (lines < 1)
        lines = 1;

    from = bottom - lines + 1;
    if (from < top)
        from = top;

    screen_block(s, from, bottom - from + 1, text, len, ink);
    return from - 1;
}

/* One line for the splash tagline or the TUI banner; NULL when there is none. */
const char *view_provision_line(knot_view_hint_t hint);

/* The same line where the setup card has something more specific to say: the
 * hotspot's name and passphrase when it is open. `buf` is only used for that
 * case; NULL when there is no line at all. */
const char *view_hint_line(knot_view_hint_t hint, char *buf, size_t cap);

#if KNOT_FACE_SETUP
/* The facts the setup face draws. The paint task holds the view's lock while a
 * face draws, so this is a plain read of the module's own storage; it is here
 * rather than in `knot/view.h` because only a face needs it. */
const knot_view_provision_t *view_provision_state(void);
#endif

#endif
