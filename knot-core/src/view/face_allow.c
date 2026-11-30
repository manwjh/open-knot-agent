#include "face.h"

#include "knot/app.h"
#include "knot/gate.h"

#include <stdio.h>
#include <string.h>

/* The access gate's card. It is a door, not an app: the glass shows it over
 * whichever page the owner was on, and the A and B keys are its two answers -
 * A allows, B denies, and nothing else is acted on while it is up. The board
 * owns the decision; this file owns only the card and the buttons.
 *
 * The card is modal in the same way the settings card is: the app underneath
 * does not change, and dismissing restores that app's own face. */

#define WHO_MAX 32u

static char g_who[WHO_MAX];
static void (*g_allow)(void);
static void (*g_deny)(void);
static bool g_up;

void knot_gate_handlers(void (*allow)(void), void (*deny)(void))
{
    g_allow = allow;
    g_deny = deny;
}

void knot_gate_prompt(const char *who)
{
    if (!who)
        who = "";

    snprintf(g_who, sizeof g_who, "%s", who);
    g_up = true;
    (void)knot_view_face("allow");
}

/* Drop the card and put the app's face back. The board's answer runs first, so
 * its pending state is already cleared when the glass moves: a poll that lands
 * in between sees "answered, not pending" and never re-shows the card. */
static void gate_answer(bool allow)
{
    void (*fn)(void) = allow ? g_allow : g_deny;

    if (fn)
        fn();

    g_up = false;
    g_who[0] = '\0';
    (void)knot_view_face(knot_app_name());
}

void knot_gate_dismiss(void)
{
    if (!g_up)
        return;

    g_up = false;
    g_who[0] = '\0';
    (void)knot_view_face(knot_app_name());
}

bool knot_gate_pending(void)
{
    return g_up;
}

/* The internal half the key routing calls: the card's two answers. */
void view_gate_answer(bool allow)
{
    gate_answer(allow);
}

static void draw(screen_t *s, const knot_view_status_t *status)
{
    (void)status;

    const int top = screen_main_top(s);
    const int bottom = screen_main_bottom(s);

    if (bottom < top)
        return;

    screen_fill(s, INK_PAPER);
    screen_center(s, top, "ALLOW ACCESS?", INK_ACCENT);
    screen_center(s, top + 2, "from", INK_DIM);
    screen_center(s, top + 3, g_who[0] ? g_who : "a device", INK_TEXT);
    screen_center(s, top + 5, "A  allow", INK_TEXT);
    screen_center(s, top + 6, "B  deny", INK_TEXT);
    screen_center(s, bottom, "auto-deny on timeout", INK_DIM);
}

static void enter(screen_t *s)
{
    /* One cell, every row: this face is a card, not the terminal. */
    screen_zoom_foot(s, 1, 1, 1);
}

static void status(screen_t *s, const knot_view_status_t *st)
{
    (void)st;
    (void)view_status_text(s, 0, "GATE", INK_ACCENT);
}

const view_face_t view_face_allow = {
    .name = "allow",
    .enter = enter,
    .draw = draw,
    .status = status,
};
